#include "cli/handlers/game/dungeon_commands.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/handlers/game/dungeon_edit_commands.h"
#include "cli/handlers/game/dungeon_expanded_commands.h"
#include "cli/handlers/game/dungeon_find_commands.h"
#include "cli/service/resources/review_file.h"
#include "cli/util/hex_util.h"
#include "cli/util/sprite_label_fields.h"
#include "core/dungeon_stream_layout_adapter.h"
#include "core/hack_manifest.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "hacks/oracle/dungeon_object_label.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "util/macro.h"
#include "zelda3/dungeon/chest_edit.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_editor_system.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_spawn_point.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/dungeon_torch_codec.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/geometry/object_geometry.h"
#include "zelda3/dungeon/minecart_edit_ops.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_census.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/dungeon/track_collision_generator.h"
#include "zelda3/dungeon/water_fill_zone.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"

namespace yaze {
namespace cli {
namespace handlers {

using util::ParseHexString;

namespace {

constexpr uint8_t kStopTileMin = 0xB7;
constexpr uint8_t kStopTileMax = 0xBA;

bool IsStopTile(uint8_t v) {
  return v >= kStopTileMin && v <= kStopTileMax;
}

struct RoomPropertyManifestContext {
  core::HackManifest manifest;
  std::optional<zelda3::DungeonStreamLayout> allocator_layout;
};

absl::StatusOr<std::optional<RoomPropertyManifestContext>>
LoadRoomPropertyManifestContext(const resources::ArgumentParser& parser,
                                bool require_object_allocator) {
  const auto manifest_path = parser.GetString("manifest");
  if (!manifest_path.has_value()) {
    return std::nullopt;
  }

  RoomPropertyManifestContext context;
  RETURN_IF_ERROR(context.manifest.LoadFromFile(*manifest_path));
  if (!require_object_allocator) {
    return std::optional<RoomPropertyManifestContext>(std::move(context));
  }

  const auto* manifest_layout = context.manifest.GetDungeonStreamLayout(
      core::DungeonStreamType::kObjects);
  if (manifest_layout == nullptr) {
    return absl::FailedPreconditionError(
        "Manifest does not define dungeon_stream_regions.objects");
  }
  if (manifest_layout->strategy != core::DungeonWriteStrategy::kCopyOnWrite) {
    return absl::FailedPreconditionError(
        "dungeon_stream_regions.objects must use copy_on_write");
  }
  zelda3::DungeonStreamLayout allocator_layout;
  ASSIGN_OR_RETURN(allocator_layout,
                   core::ToDungeonStreamAllocatorLayout(
                       core::DungeonStreamType::kObjects, *manifest_layout));
  context.allocator_layout = std::move(allocator_layout);
  return std::optional<RoomPropertyManifestContext>(std::move(context));
}

absl::Status ValidateManifestWriteRanges(
    const core::HackManifest& manifest,
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges) {
  if (!manifest.AnalyzePcWriteRanges(ranges).empty()) {
    return absl::PermissionDeniedError("Write conflict with Hack Manifest");
  }
  return absl::OkStatus();
}

absl::Status ValidateObjectStreamHeaderManifestConflicts(
    const Rom& rom, int room_id, const RoomPropertyManifestContext& context) {
  if (!context.allocator_layout.has_value()) {
    return absl::FailedPreconditionError(
        "Object-stream header manifest is missing allocator capability");
  }

  std::vector<std::pair<uint32_t, uint32_t>> ranges;

  uint32_t pointer_table_snes = 0;
  ASSIGN_OR_RETURN(pointer_table_snes,
                   rom.ReadLong(zelda3::kRoomObjectPointer));
  const uint32_t pointer_table_pc = SnesToPc(pointer_table_snes);
  const uint64_t pointer_slot = static_cast<uint64_t>(pointer_table_pc) +
                                static_cast<uint64_t>(room_id) * 3u;
  if (pointer_slot + 3u > rom.size()) {
    return absl::OutOfRangeError(
        "Selected object pointer slot is outside the ROM");
  }

  uint32_t stream_snes = 0;
  ASSIGN_OR_RETURN(stream_snes, rom.ReadLong(static_cast<int>(pointer_slot)));
  const uint32_t stream_pc = SnesToPc(stream_snes);
  if (static_cast<uint64_t>(stream_pc) + 2u > rom.size()) {
    return absl::OutOfRangeError(
        "Selected object stream header is outside the ROM");
  }
  ranges.emplace_back(stream_pc, stream_pc + 2u);

  for (const auto& range : context.allocator_layout->allocation_ranges) {
    ranges.emplace_back(range.begin, range.end);
  }
  const uint64_t cow_pointer_slot =
      static_cast<uint64_t>(context.allocator_layout->pointer_table_pc) +
      static_cast<uint64_t>(room_id) * 3u;
  if (cow_pointer_slot + 3u > std::numeric_limits<uint32_t>::max()) {
    return absl::OutOfRangeError("Selected COW pointer range overflows");
  }
  ranges.emplace_back(static_cast<uint32_t>(cow_pointer_slot),
                      static_cast<uint32_t>(cow_pointer_slot + 3u));

  const uint64_t door_pointer_slot =
      static_cast<uint64_t>(zelda3::kDoorPointers) +
      static_cast<uint64_t>(room_id) * 3u;
  if (door_pointer_slot + 3u > std::numeric_limits<uint32_t>::max()) {
    return absl::OutOfRangeError("Selected door pointer range overflows");
  }
  ranges.emplace_back(static_cast<uint32_t>(door_pointer_slot),
                      static_cast<uint32_t>(door_pointer_slot + 3u));

  return ValidateManifestWriteRanges(context.manifest, ranges);
}

constexpr uint32_t kSpritesetOffset = 3;

absl::StatusOr<zelda3::Room::StagedRanges> CollectRoomHeaderWriteRanges(
    const Rom& rom, int room_id, bool native_spriteset) {
  ASSIGN_OR_RETURN(const uint32_t header_pc,
                   ResolveRoomHeaderPcStrict(rom, room_id));

  ASSIGN_OR_RETURN(const uint32_t message_pc,
                   zelda3::ResolveRoomMessageIdPc(rom.vector(), room_id));

  if (native_spriteset && header_pc < message_pc + 2u &&
      message_pc < header_pc + 14u) {
    return absl::FailedPreconditionError("Room header overlaps message word");
  }
  return zelda3::Room::StagedRanges{{header_pc, header_pc + 14u},
                                    {message_pc, message_pc + 2u}};
}

// Merge stop tiles from |existing| into |generated| without overwriting
// track tiles that were just produced. Stop tiles in |existing| that sit on
// cells that are zero in |generated| are copied across unchanged.
void MergeStopTiles(const zelda3::CustomCollisionMap& existing,
                    zelda3::CustomCollisionMap& generated) {
  for (int i = 0; i < static_cast<int>(existing.tiles.size()); ++i) {
    if (IsStopTile(existing.tiles[i]) && generated.tiles[i] == 0) {
      generated.tiles[i] = existing.tiles[i];
    }
  }
}

absl::Status SaveTrackCollisionRom(Rom* rom,
                                   const resources::ArgumentParser& parser,
                                   resources::OutputFormatter& formatter) {
  if (parser.HasFlag("mock-rom")) {
    formatter.AddField("save_status", "mock-rom-skipped");
    return absl::OkStatus();
  }

  Rom::SaveSettings save_settings;
  save_settings.require_backup = true;
  auto save_status = rom->SaveToFile(save_settings);
  if (!save_status.ok()) {
    formatter.AddField("save_error", std::string(save_status.message()));
    return save_status;
  }

  formatter.AddField("save_status", "saved");
  return absl::OkStatus();
}

// Decimal collision-cell coordinate; "0x" selects hex.
bool ParseTrackCellCoord(absl::string_view token, int* out) {
  token = absl::StripAsciiWhitespace(token);
  if (absl::StartsWithIgnoreCase(token, "0x")) {
    return ParseHexString(token, out);
  }
  return absl::SimpleAtoi(token, out);
}

// Cells whose explicit override differs between two collision maps.
std::vector<int> DiffCollisionCells(const zelda3::CustomCollisionMap& a,
                                    const zelda3::CustomCollisionMap& b) {
  std::vector<int> cells;
  for (int i = 0; i < 64 * 64; ++i) {
    const bool ha = a.HasOverride(i);
    const bool hb = b.HasOverride(i);
    if (ha != hb || (ha && a.tiles[i] != b.tiles[i])) {
      cells.push_back(i);
    }
  }
  return cells;
}

// Fails before any write when a requested switch promotion did not land on a
// generated corner: the regenerated map would otherwise be written without
// the switch the caller asked for.
absl::Status RequireSwitchPromotionsMatched(
    int room_id, const zelda3::TrackCollisionResult& result,
    resources::OutputFormatter& formatter) {
  if (result.unmatched_switch_promotions.empty()) {
    return absl::OkStatus();
  }
  formatter.BeginArray("unmatched_switch_promotions");
  for (const auto& [x, y] : result.unmatched_switch_promotions) {
    formatter.BeginObject();
    formatter.AddField("x", x);
    formatter.AddField("y", y);
    if (x >= 0 && x < 64 && y >= 0 && y < 64) {
      formatter.AddHexField("generated_tile",
                            result.collision_map.tiles[y * 64 + x], 2);
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  const auto& [x, y] = result.unmatched_switch_promotions.front();
  return absl::FailedPreconditionError(absl::StrFormat(
      "Room 0x%03X: --promote-switch (%d,%d) is not a generated corner, so no "
      "switch was produced; nothing written. To change one curated cell use "
      "dungeon-set-track-cell --room 0x%03X --x %d --y %d --type switch",
      room_id, x, y, room_id, x, y));
}

// How many curated overrides the regenerated map would replace or drop.
void ReportExistingCollisionDelta(Rom* rom, int room_id,
                                  const zelda3::CustomCollisionMap& generated,
                                  resources::OutputFormatter& formatter) {
  auto existing = zelda3::LoadCustomCollisionMap(rom, room_id);
  if (!existing.ok() || !existing->has_data) {
    formatter.AddField("existing_cells_changed", 0);
    return;
  }
  const int changed =
      static_cast<int>(DiffCollisionCells(*existing, generated).size());
  formatter.AddField("existing_cells_changed", changed);
  if (changed > 0) {
    formatter.AddField(
        "existing_collision_warning",
        absl::StrFormat("Regenerating replaces %d curated collision cell(s); "
                        "use dungeon-set-track-cell for a single-cell edit",
                        changed));
  }
}

// Helper to load sprite registry from file if --sprite-registry flag is provided
absl::Status MaybeLoadSpriteRegistry(const resources::ArgumentParser& parser) {
  auto registry_path = parser.GetString("sprite-registry");
  if (!registry_path.has_value()) {
    return absl::OkStatus();  // Flag not provided, nothing to load
  }

  std::ifstream file(registry_path.value());
  if (!file.is_open()) {
    return absl::NotFoundError(absl::StrFormat(
        "Could not open sprite registry: %s", registry_path.value()));
  }

  std::stringstream buffer;
  buffer << file.rdbuf();
  return zelda3::GetResourceLabels().ImportOracleSpriteRegistry(buffer.str());
}

}  // namespace

absl::Status LoadDungeonSpriteRegistryArg(
    const resources::ArgumentParser& parser) {
  return MaybeLoadSpriteRegistry(parser);
}

absl::Status WriteDungeonSpawnPointReport(Rom* rom, int spawn_id,
                                          resources::OutputFormatter& formatter,
                                          std::string_view object_title) {
  if (spawn_id < 0 || spawn_id >= zelda3::kNumDungeonSpawnPoints) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Dungeon spawn point ID %d out of range (0x00-0x06).", spawn_id));
  }

  auto spawn_or = zelda3::DungeonSpawnPoint::Load(*rom, spawn_id);
  if (!spawn_or.ok()) {
    return spawn_or.status();
  }
  const auto& spawn = spawn_or.value();

  if (!object_title.empty()) {
    formatter.BeginObject(std::string(object_title));
  }

  formatter.AddHexField("spawn_id", spawn_id, 2);
  formatter.AddField("is_spawn_point", true);
  formatter.AddHexField("room_id", spawn.room_id, 4);
  formatter.AddHexField("dungeon_id", spawn.dungeon_id, 2);
  formatter.AddHexField("quadrant", spawn.quadrant, 2);
  formatter.AddHexField("overworld_door_tilemap", spawn.overworld_door_tilemap,
                        4);
  formatter.AddHexField("entrance_id", spawn.entrance_id, 4);

  formatter.BeginObject("position");
  formatter.AddField("x", static_cast<int>(spawn.x_coordinate));
  formatter.AddField("y", static_cast<int>(spawn.y_coordinate));
  formatter.EndObject();

  formatter.BeginObject("camera");
  formatter.AddField("horizontal_scroll",
                     static_cast<int>(spawn.horizontal_scroll));
  formatter.AddField("vertical_scroll",
                     static_cast<int>(spawn.vertical_scroll));
  formatter.AddField("trigger_x", static_cast<int>(spawn.camera_trigger_x));
  formatter.AddField("trigger_y", static_cast<int>(spawn.camera_trigger_y));
  formatter.EndObject();

  formatter.BeginObject("properties");
  formatter.AddHexField("main_gfx", spawn.main_gfx, 2);
  formatter.AddHexField("floor", spawn.floor, 2);
  formatter.AddHexField("layer", spawn.layer, 2);
  formatter.AddHexField("camera_scroll_controller",
                        spawn.camera_scroll_controller, 2);
  formatter.AddHexField("song", spawn.song, 2);
  formatter.EndObject();

  formatter.BeginObject("camera_boundaries");
  formatter.AddHexField("qn", spawn.camera_scroll_boundaries[0], 2);
  formatter.AddHexField("fn", spawn.camera_scroll_boundaries[1], 2);
  formatter.AddHexField("qs", spawn.camera_scroll_boundaries[2], 2);
  formatter.AddHexField("fs", spawn.camera_scroll_boundaries[3], 2);
  formatter.AddHexField("qw", spawn.camera_scroll_boundaries[4], 2);
  formatter.AddHexField("fw", spawn.camera_scroll_boundaries[5], 2);
  formatter.AddHexField("qe", spawn.camera_scroll_boundaries[6], 2);
  formatter.AddHexField("fe", spawn.camera_scroll_boundaries[7], 2);
  formatter.EndObject();

  if (!object_title.empty()) {
    formatter.EndObject();
  }
  return absl::OkStatus();
}

absl::Status DungeonListSpritesCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  // Load custom sprite registry if provided (e.g., Oracle of Secrets)
  auto registry_status = MaybeLoadSpriteRegistry(parser);
  if (!registry_status.ok()) {
    return registry_status;
  }

  auto room_id_str = parser.GetString("room").value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
  }

  formatter.BeginObject("Dungeon Room Sprites");
  formatter.AddField("room_id", room_id);

  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();
  const auto& sprites = room.GetSprites();

  formatter.AddField("total_sprites", static_cast<int>(sprites.size()));
  formatter.AddField("status", "success");

  formatter.BeginArray("sprites");
  for (const auto& sprite : sprites) {
    formatter.BeginObject();
    formatter.AddHexField("sprite_id", sprite.id(), 2);
    util::AddSpriteNameFields(formatter, sprite.id());
    formatter.AddField("x", sprite.x());
    formatter.AddField("y", sprite.y());
    formatter.AddField("subtype", sprite.subtype());
    formatter.AddField("layer", sprite.layer());
    if (sprite.key_drop() > 0) {
      formatter.AddField("key_drop", sprite.key_drop());
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();

  return absl::OkStatus();
}

namespace {

absl::Status WriteSavedRoom(Rom* rom, const resources::ArgumentParser& parser,
                            resources::OutputFormatter& formatter,
                            const project::YazeProject* project,
                            bool export_room) {
  // Load custom sprite registry if provided (e.g., Oracle of Secrets)
  auto registry_status = MaybeLoadSpriteRegistry(parser);
  if (!registry_status.ok()) {
    return registry_status;
  }

  auto room_id_str = parser.GetString("room").value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
  }

  const int room_count = zelda3::ResolveRoomCount(rom->vector());
  if (room_id < 0 || room_id >= room_count) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Dungeon room ID must be in 0x000..0x%03X", room_count - 1));
  }
  const auto objects_out = parser.GetString("objects-out");
  if ((objects_out || parser.HasFlag("objects-out")) &&
      (!export_room || !objects_out || parser.HasFlag("write") ||
       std::filesystem::path(*objects_out).extension() != ".bin")) {
    return absl::InvalidArgumentError(
        "Use dungeon-export-room --objects-out=<new.bin>");
  }
  const bool relationships = parser.HasFlag("include-relationships");
  const auto expanded_ctx =
      ResolveExpandedRoomReadContext(*rom, parser, project);
  const zelda3::ExpandedEntityCatalog* expanded = expanded_ctx.catalog();
  std::optional<zelda3::DungeonStreamRecord> inspected;
  if (export_room || relationships) {
    ASSIGN_OR_RETURN(inspected,
                     zelda3::InspectDungeonObjectStream(
                         *rom, room_id, expanded_ctx.expanded_object_records));
  }
  if (export_room) {
    RETURN_IF_ERROR(ResolveRoomHeaderPcStrict(*rom, room_id).status());
    RETURN_IF_ERROR(zelda3::ReadDungeonSpriteStream(*rom, room_id).status());
    RETURN_IF_ERROR(zelda3::ReadDungeonPotItemStream(*rom, room_id).status());
    RETURN_IF_ERROR(zelda3::ValidateDungeonTorchTable(*rom, room_id));
    ASSIGN_OR_RETURN(const auto length, rom->ReadWord(zelda3::kBlocksLength));
    if (length > 0x200 || length % 4 != 0) {
      return absl::FailedPreconditionError(
          "Invalid pushable block table length");
    }
  }
  if (relationships) {
    ASSIGN_OR_RETURN(const auto header_pc,
                     ResolveRoomHeaderPcStrict(*rom, room_id));
    const auto& stream = *inspected;
    ASSIGN_OR_RETURN(const auto sprites,
                     zelda3::ReadDungeonSpriteStream(*rom, room_id));
    auto hash_bytes = [](const std::vector<uint8_t>& bytes) {
      return core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    };
    formatter.BeginObject("inspection");
    formatter.AddField("schema_version", 1);
    formatter.AddHexField("room_header_pc", header_pc, 6);
    formatter.AddHexField("object_pointer_slot_pc", stream.pointer_slot_pc, 6);
    formatter.AddHexField("object_stream_pc", stream.data_pc, 6);
    formatter.AddField("rom_body_sha256", hash_bytes(rom->vector()));
    formatter.AddField("object_stream_sha256",
                       hash_bytes(stream.encoded_stream));
    formatter.AddField("sprite_stream_sha256",
                       hash_bytes(sprites.encoded_stream));
    formatter.AddField("project_context", project ? project->filepath : "");
    formatter.AddField("runtime_qualified", false);
    formatter.AddField("entry_scope",
                       "direct regular entrance table rows only");
    formatter.EndObject();
  }

  // Load full room to get objects, doors, and stairs
  zelda3::Room room = zelda3::LoadRoomFromRom(
      rom, room_id, expanded, expanded_ctx.expanded_object_records);
  RETURN_IF_ERROR(room.object_load_status());
  const bool include_objects =
      export_room || relationships || parser.HasFlag("include-objects");
  const auto& tile_objects = room.GetTileObjects();

  if (export_room) {
    if (!room.AreObjectsLoaded() || !room.AreTorchesLoaded() ||
        !room.AreBlocksLoaded() || !room.AreChestsLoaded()) {
      return absl::FailedPreconditionError(
          "Saved room tables could not be decoded");
    }
    formatter.AddField("format", "z3ed.saved-room");
    formatter.AddField("version", 1);
    formatter.AddField("room_width_px", 512);
    formatter.AddField("room_height_px", 512);
    formatter.BeginArray("domains");
    for (const auto* domain :
         {"properties", "objects", "special_objects", "doors", "sprites",
          "staircases", "chests", "pot_items"}) {
      formatter.AddArrayItem(domain);
    }
    formatter.EndArray();
  }
  if (export_room ||
      (relationships && parser.HasFlag("include-staircase-resolution") &&
       room.AreTorchesLoaded() && room.AreBlocksLoaded() &&
       zelda3::ValidateDungeonTorchTable(*rom, room_id).ok())) {
    formatter.BeginArray("special_objects");
    for (const auto& object : tile_objects) {
      if (zelda3::UsesRoomObjectStream(object)) {
        continue;
      }
      const bool torch = (object.options() & zelda3::ObjectOption::Torch) !=
                         zelda3::ObjectOption::Nothing;
      formatter.BeginObject();
      formatter.AddField("entity_kind", torch ? "torch" : "pushable_block");
      formatter.AddHexField("object_id", object.id_, 3);
      formatter.AddField("coordinate_space", "room_tile8");
      formatter.AddField("x", object.x());
      formatter.AddField("y", object.y());
      formatter.AddField("layer", object.GetLayerValue());
      if (torch) {
        formatter.AddField("lit", object.lit_);
        formatter.AddField("reserved_bit", object.torch_reserved_bit());
      } else {
        formatter.AddField("behavior_layer", object.block_behavior_layer());
        formatter.AddField("load_order", object.block_load_order());
      }
      formatter.EndObject();
    }
    formatter.EndArray();
  }
  formatter.AddField("status", "success");
  const std::string room_name = zelda3::GetRoomLabel(room.id());
  formatter.AddField("name", room_name);
  formatter.AddField("room_name", room_name);
  formatter.AddField("room_id", room.id());
  formatter.AddField("room_type", "Dungeon Room");

  // Room properties from Room data
  formatter.BeginObject("properties");
  formatter.AddField("blockset", room.blockset());
  formatter.AddField("spriteset", room.spriteset());
  formatter.AddField("palette", room.palette());
  formatter.AddField("layout", room.layout_id());
  formatter.AddField("floor1", room.floor1());
  formatter.AddField("floor2", room.floor2());
  formatter.AddField("effect", static_cast<int>(room.effect()));
  formatter.AddField("tag1", static_cast<int>(room.tag1()));
  formatter.AddField("tag2", static_cast<int>(room.tag2()));

  if (relationships || export_room) {
    formatter.AddField("bg2_mode", room.layer2_mode());
    formatter.AddField("collision_mode", static_cast<int>(room.collision()));
    formatter.AddField("is_dark", room.IsDark());
  }

  // Check object counts for simple heuristics
  const int object_count = include_objects
                               ? static_cast<int>(std::count_if(
                                     tile_objects.begin(), tile_objects.end(),
                                     zelda3::UsesRoomObjectStream))
                               : static_cast<int>(tile_objects.size());
  formatter.AddField("object_count", object_count);

  formatter.EndObject();

  RoomObjectLabelsLoad loaded_labels;
  if (include_objects) {
    ASSIGN_OR_RETURN(loaded_labels, LoadRoomObjectLabels(parser, project));
  }
  const zelda3::RoomObjectLabelTable* object_labels = loaded_labels.get();
  if (object_labels != nullptr) {
    formatter.AddField("object_labels", object_labels->source_path());
  }
  if (!loaded_labels.warning.empty()) {
    formatter.AddField("object_labels_warning", loaded_labels.warning);
  }

  if (include_objects) {
    // Resolve against the same bound project and catalog as the object stream.
    formatter.BeginArray("construction_catalog");
    if (expanded) {
      for (const auto& [id, def] : expanded->objects()) {
        formatter.BeginObject();
        formatter.AddField("id", static_cast<int>(id));
        formatter.AddField("family", "expanded");
        formatter.AddField("name", def.display_name);
        formatter.AddField("slug", def.slug);
        formatter.AddField("width", static_cast<int>(def.width_tiles));
        formatter.AddField("height", static_cast<int>(def.height_tiles));
        formatter.AddField("compiled", def.compiled_in_rom);
        formatter.AddField(
            "oriented",
            def.draw_kind == zelda3::ExpandedObjectDrawKind::kOrientedVariants);
        formatter.AddField(
            "passive",
            def.collision_kind == zelda3::ExpandedObjectCollisionKind::kNone &&
                def.aux_snes == 0);
        formatter.EndObject();
      }
    }
    if (rom && zelda3::oracle::IsEditableOracleRom(project, *rom)) {
      using Custom = zelda3::CustomObjectManager;
      for (int id : Custom::RuntimeObjectIds(true)) {
        const auto files = Custom::Get().GetEffectiveFileList(id);
        const int count = Custom::RuntimeSubtypeCountForObject(id);
        for (int n = 0; n < count && n < static_cast<int>(files.size()); ++n) {
          if (files[n].empty())
            continue;
          formatter.BeginObject();
          formatter.AddField("id", id);
          formatter.AddField("family", "custom");
          formatter.AddField("param", n);
          formatter.AddField("name",
                             std::filesystem::path(files[n]).stem().string());
          // Bind this fixed wall only when the active Oracle slot resolves.
          if (id == 0x31 && n == 13 && files[n] == "wall_sword_house.bin" &&
              !Custom::Get().GetBasePath().empty()) {
            auto asset = Custom::Get().GetObjectInternal(id, n);
            if (asset.ok() && *asset && !(*asset)->IsEmpty()) {
              const auto box = (*asset)->GetBoundingBox();
              if (box.min_x == 0 && box.min_y == 0) {
                formatter.AddField("width", box.width());
                formatter.AddField("height", box.height());
              }
            }
          }
          formatter.EndObject();
        }
      }
    }
    formatter.EndArray();
    formatter.BeginArray("objects");
    absl::Status chest_mapping;
    if (relationships) {
      chest_mapping = room.AreChestsLoaded()
                          ? zelda3::ValidateChestObjectMapping(tile_objects,
                                                               room.GetChests())
                          : absl::FailedPreconditionError(
                                "Chest contents table unavailable");
    }
    int stream_index = 0;
    for (size_t index = 0; index < tile_objects.size(); ++index) {
      const auto& object = tile_objects[index];
      if (!zelda3::UsesRoomObjectStream(object)) {
        continue;
      }

      const auto encoded = object.EncodeObjectToBytes();
      formatter.BeginObject();
      formatter.AddHexField("object_id", static_cast<uint16_t>(object.id_), 3);
      formatter.AddField("entity_kind", "room_object");
      const auto label =
          zelda3::ResolveDungeonObjectLabel(object.id_, room_id, project, rom);
      const auto display = zelda3::ResolveRoomObjectDisplayName(
          object, room_id, project, rom, expanded, object_labels);
      if (object.is_expanded_) {
        formatter.AddField("name", display.name);
        formatter.AddField("name_source", "expanded_object_catalog");
      } else if (std::string_view(label.source) == "vanilla_object_catalog" &&
                 display.source == zelda3::RoomObjectNameSource::kCustom) {
        formatter.AddField("name", display.name);
        formatter.AddField("name_source", "project_object_labels");
      } else {
        formatter.AddField("name", label.name);
        formatter.AddField("name_source", label.source);
      }
      if (!display.vanilla_name.empty())
        formatter.AddField("vanilla_name", display.vanilla_name);
      if (label.interaction)
        formatter.AddField("interaction_note", label.interaction);
      formatter.AddField("coordinate_space", "room_tile8");
      formatter.AddField("subtype", zelda3::RoomObject::DetermineObjectType(
                                        encoded.b1, encoded.b3));
      formatter.AddField("x", static_cast<int>(object.x()));
      formatter.AddField("y", static_cast<int>(object.y()));
      formatter.AddField("size", static_cast<int>(object.size()));
      AddExpandedObjectFields(formatter, object, expanded);
      formatter.AddField("stream_index", stream_index++);
      formatter.AddField("stream_layer",
                         static_cast<int>(object.GetLayerValue()));
      formatter.AddField("stream_options", static_cast<int>(object.options()));
      formatter.AddField("stream_both", object.all_bgs_);
      formatter.AddField(
          "stream_valid",
          zelda3::ValidateRoomObjectStreamEntryForSave(object).ok());
      if (export_room) {
        formatter.AddField("layer", object.GetLayerValue());
        formatter.AddField("options", static_cast<int>(object.options()));
        formatter.AddField("all_bgs", object.all_bgs_);
      }
      if (relationships) {
        formatter.AddField("decoded_object_index", static_cast<int>(index));
        formatter.AddField("object_list", object.GetLayerValue());
        if (chest_mapping.ok() && zelda3::IsStatefulChestObjectId(object.id_)) {
          const auto reward = zelda3::ChestIndexForObject(tile_objects, index);
          if (reward)
            formatter.AddField("room_reward_index", static_cast<int>(*reward));
        }
      }
      formatter.EndObject();
    }
    formatter.EndArray();
    if (relationships) {
      formatter.BeginObject("chest_mapping");
      formatter.AddField("status",
                         chest_mapping.ok() ? "resolved" : "unavailable");
      if (!chest_mapping.ok())
        formatter.AddField("reason", std::string(chest_mapping.message()));
      formatter.EndObject();
    }
  }

  // Export Sprites (project names when --project-context renames the slot)
  room.LoadSprites();
  formatter.BeginArray("sprites");
  int sprite_index = 0;
  for (const auto& sprite : room.GetSprites()) {
    formatter.BeginObject();
    if (relationships || export_room) {
      formatter.AddField("index", sprite_index++);
      formatter.AddField("coordinate_space", "room_tile16");
      formatter.AddField("key_drop", sprite.key_drop());
    }
    formatter.AddHexField("sprite_id", sprite.id(), 2);
    util::AddSpriteNameFields(formatter, sprite.id());
    formatter.AddField("x", sprite.x());
    formatter.AddField("y", sprite.y());
    formatter.AddField("subtype", sprite.subtype());
    formatter.AddField("layer", sprite.layer());
    formatter.EndObject();
  }
  formatter.EndArray();

  // Export Doors
  formatter.BeginArray("doors");
  const auto& doors = room.GetDoors();
  for (size_t index = 0; index < doors.size(); ++index) {
    const auto& door = doors[index];
    formatter.BeginObject();
    formatter.AddField("index", static_cast<int>(index));
    formatter.AddField("entity_kind", "door");
    formatter.AddField("position", door.position);
    if (export_room) {
      formatter.AddField("direction_id", static_cast<int>(door.direction));
      formatter.AddField("byte1", door.byte1);
      formatter.AddField("byte2", door.byte2);
    }
    formatter.AddField("direction", std::string(door.GetDirectionName()));
    formatter.AddField("type", std::string(door.GetTypeName()));
    formatter.AddHexField("type_id", static_cast<uint8_t>(door.type), 2);
    const bool expanded_door = zelda3::IsExpandedDoorType(door.type);
    formatter.AddField("is_expanded_door", expanded_door);
    if (expanded_door) {
      const auto* door_def =
          expanded != nullptr
              ? expanded->FindDoor(static_cast<uint8_t>(door.type))
              : nullptr;
      formatter.AddField(
          "expanded_door_slug",
          door_def != nullptr
              ? door_def->slug
              : absl::StrFormat("expanded_door.%02X",
                                static_cast<uint8_t>(door.type)));
      if (door_def != nullptr) {
        formatter.AddHexField("base_behavior",
                              static_cast<uint8_t>(door_def->base_behavior), 2);
        formatter.AddField(
            "minecart_portal",
            (door_def->flags & zelda3::kExpandedDoorFlagMinecartPortal) != 0);
        formatter.AddField("compiled_in_rom", door_def->compiled_in_rom);
      }
    }
    auto [tx, ty] = door.GetTileCoords();
    formatter.AddField("tile_x", tx);
    formatter.AddField("tile_y", ty);
    const auto [px, py, width, height] = door.GetBounds();
    formatter.BeginObject("bounds_px");
    formatter.AddField("x", px);
    formatter.AddField("y", py);
    formatter.AddField("width", width);
    formatter.AddField("height", height);
    formatter.AddField("coordinate_space", "room_pixels");
    formatter.EndObject();
    formatter.EndObject();
  }
  formatter.EndArray();

  // The engine assigns destination slots by collision replay, including the
  // room layout prefix. Placement order alone can name a different room.
  zelda3::RoomLayout layout(rom);
  const auto layout_status = layout.LoadLayout(room.layout_id());
  auto input = zelda3::MakeRoomCollisionInput(room);
  const auto& prefix = layout.GetObjects();
  input.objects.insert(input.objects.begin(), prefix.begin(), prefix.end());
  const auto resolutions = zelda3::ResolveVanillaStaircaseSlots(*rom, input);
  auto write_staircases = [&](bool detailed) {
    for (const auto& resolution : resolutions) {
      if (resolution.object_index < prefix.size())
        continue;
      const auto index = resolution.object_index - prefix.size();
      const auto& object = tile_objects[index];
      formatter.BeginObject();
      if (detailed) {
        formatter.AddField("object_index", static_cast<int>(index));
        formatter.AddHexField("object_id", object.id_, 3);
        formatter.AddField("x", object.x());
        formatter.AddField("y", object.y());
        formatter.AddField("stream_index", object.GetLayerValue());
        if (relationships) {
          formatter.AddField("object_list", object.GetLayerValue());
        }
      } else {
        formatter.AddField("tile_x", object.x());
        formatter.AddField("tile_y", object.y());
      }
      const char* status = "trigger_unavailable";
      switch (resolution.status) {
        case zelda3::StaircaseSlotStatus::kResolved:
          status = "resolved";
          break;
        case zelda3::StaircaseSlotStatus::kTriggerUnavailable:
          break;
        case zelda3::StaircaseSlotStatus::kOverlappingStairs:
          status = "overlapping_stairs";
          break;
        case zelda3::StaircaseSlotStatus::kOutsideRoom:
          status = "outside_room";
          break;
        case zelda3::StaircaseSlotStatus::kTooManyStairs:
          status = "too_many_stairs";
          break;
      }
      if (detailed)
        formatter.AddField("vanilla_status", status);
      if (resolution.slot && layout_status.ok()) {
        formatter.AddField("vanilla_slot", *resolution.slot);
        formatter.AddHexField("vanilla_destination_room",
                              room.staircase_destination_room(*resolution.slot),
                              3);
        formatter.AddField("vanilla_arrival_plane",
                           room.staircase_plane(*resolution.slot));
      }
      int destination = -1;
      if (!layout_status.ok())
        status = "layout_unavailable";
      const bool blocked = zelda3::StaircaseTouchesCustomCollision(
          object, room.custom_collision());
      if (detailed)
        formatter.AddField("custom_collision_overlap", blocked);
      if (blocked)
        status = "custom_collision";
      if (resolution.slot && layout_status.ok() && !blocked) {
        const int engine_slot = *resolution.slot + 1;
        const auto transition = zelda3::ResolveDungeonTransition(
            *rom, room.id(), engine_slot,
            room.staircase_room(*resolution.slot));
        formatter.AddField("engine_slot", engine_slot);
        formatter.AddField(
            "destination_source",
            zelda3::DungeonTransitionMethodName(transition.method));
        if (transition.override_destination >= 0) {
          formatter.AddHexField("override_destination_room",
                                transition.override_destination, 3);
        }
        destination = transition.destination;
        if (destination >= 0) {
          formatter.AddHexField("destination_room", transition.destination, 3);
        } else {
          status = "unsupported_dispatch";
        }
      }
      if (!detailed) {
        formatter.AddField("label",
                           destination >= 0
                               ? absl::StrFormat("To 0x%03X", destination)
                               : std::string("Unresolved stair"));
      }
      formatter.AddField("status", status);
      if (resolution.slot && layout_status.ok() && !blocked) {
        formatter.AddField("slot", *resolution.slot);
        formatter.AddField("arrival_plane",
                           room.staircase_plane(*resolution.slot));
      }
      formatter.EndObject();
    }
  };
  formatter.BeginArray("staircases");
  write_staircases(false);
  formatter.EndArray();
  if (relationships || parser.HasFlag("include-staircase-resolution")) {
    formatter.BeginObject("staircase_resolution");
    formatter.AddField("model", "vanilla_collision_preview");
    formatter.AddField("destination_model", "compiled_transition_dispatch");
    formatter.AddField("runtime_qualified", false);
    formatter.AddField("layout_loaded", layout_status.ok());
    formatter.AddField("custom_collision", room.has_custom_collision());
    formatter.BeginArray("objects");
    write_staircases(true);
    formatter.EndArray();
    formatter.EndObject();
  }

  // Export Chests
  formatter.BeginArray("chests");
  int reward_index = 0;
  for (const auto& chest : room.GetChests()) {
    formatter.BeginObject();
    if (relationships) {
      formatter.AddField("room_reward_index", reward_index++);
    }
    formatter.AddHexField("item_id", chest.id, 2);
    formatter.AddField("item_name", zelda3::GetItemReceiptLabel(chest.id));
    formatter.AddField("item_name_source",
                       zelda3::GetItemReceiptLabelSource(chest.id));
    formatter.AddField("is_big_chest", chest.size);
    formatter.EndObject();
  }
  formatter.EndArray();

  if (relationships || export_room) {
    RETURN_IF_ERROR(
        WriteDungeonPotItems(*rom, room_id, true, "pot_items", formatter));
  }
  if (relationships) {
    RETURN_IF_ERROR(WriteDungeonRegularEntrances(
        *rom, room_id, std::nullopt, "direct_entrances", formatter));
    if (parser.HasFlag("include-staircase-resolution")) {
      const bool oracle = zelda3::oracle::IsEditableOracleRom(project, *rom);
      formatter.AddField("oracle_systems", oracle);
      if (oracle && room_id < 0x100 &&
          zelda3::HasWaterFillReservedRegion(rom->vector().size())) {
        const auto zones = zelda3::LoadWaterFillTable(rom);
        if (zones.ok()) {
          if (const auto* zone =
                  zelda3::FindWaterFillZoneForRoom(*zones, room_id)) {
            formatter.BeginObject("water_zone");
            formatter.AddField("mask", static_cast<int>(zone->sram_bit_mask));
            formatter.AddField("wide",
                               (rom->vector()[zelda3::kWaterFillTableStart] &
                                zelda3::kWaterFillVersion2Bit) != 0);
            formatter.BeginArray("offsets");
            for (auto offset : zone->fill_offsets)
              formatter.AddRawJsonArrayItem(std::to_string(offset));
            formatter.EndArray();
            formatter.EndObject();
          }
        }
      }
      // Preserve explicit zero overrides. Missing data is distinct from an
      // inspected room with no overrides.
      const auto collision = zelda3::LoadCustomCollisionMap(rom, room_id);
      if (collision.ok() &&
          room_id < zelda3::ResolveContiguousRoomCount(rom->vector())) {
        formatter.BeginArray("collision_overrides");
        for (size_t i = 0; i < collision->tiles.size(); ++i) {
          if (collision->HasOverride(i))
            formatter.AddRawJsonArrayItem(
                std::to_string(i * 256 + collision->tiles[i]));
        }
        formatter.EndArray();
      }
      zelda3::RoomLinkFactsCache cache(rom);
      const auto links = zelda3::CollectRoomLinks(
          room_id, cache.AsLookup(),
          project
              ? zelda3::RoomCensusWarpTagsFromManifest(project->hack_manifest)
              : std::set<uint8_t>{},
          cache.room_count());
      if (cache.status().ok()) {
        formatter.BeginArray("room_links");
        for (const auto& link : links) {
          if (!link.strong || link.to < 0 ||
              link.kind == zelda3::RoomReferenceKind::kHeaderOnly)
            continue;
          formatter.BeginObject();
          formatter.AddField("from", link.from);
          formatter.AddField("target", link.to);
          formatter.AddField("kind", zelda3::RoomReferenceKindName(link.kind));
          formatter.AddField("door", link.door);
          formatter.AddField("slot", link.slot);
          if (link.transition)
            formatter.AddField("source", zelda3::DungeonTransitionMethodName(
                                             link.transition->method));
          formatter.EndObject();
        }
        formatter.EndArray();
      }
    }
    WriteDungeonSharedPaletteScope(*rom, room_id, formatter);
  }
  // Write only after the room and its related streams passed validation. The
  // exact stream includes layer and door delimiters lost in an object list.
  if (objects_out) {
    const auto& bytes = inspected->encoded_stream;
    RETURN_IF_ERROR(resources::WriteNewReviewFile(*objects_out, bytes));
    formatter.AddField("objects_out", *objects_out);
    formatter.AddField("objects_bytes", static_cast<int>(bytes.size()));
    formatter.AddField(
        "objects_sha256",
        core::ComputeSourceArtifactSha256(std::string_view(
            reinterpret_cast<const char*>(bytes.data()), bytes.size())));
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status DungeonDescribeRoomCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  return WriteSavedRoom(rom, parser, formatter, project_, false);
}

absl::Status DungeonListChestsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_opt = parser.GetString("room");

  bool has_room_filter = room_id_opt.has_value();
  int room_filter = -1;
  if (has_room_filter) {
    if (!ParseHexString(room_id_opt.value(), &room_filter)) {
      return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
    }
  }

  int total_rooms = 0;
  int rooms_with_chests = 0;
  int total_chests = 0;
  std::map<int, int> item_counts;

  formatter.BeginObject("Dungeon Chests");
  formatter.AddField("room_filter", has_room_filter
                                        ? absl::StrFormat("0x%02X", room_filter)
                                        : "all");

  const int room_count = zelda3::ResolveRoomCount(rom->vector());
  if (has_room_filter && (room_filter < 0 || room_filter >= room_count)) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Dungeon room ID must be in 0x000..0x%03X", room_count - 1));
  }

  formatter.BeginArray("rooms");
  int start_room = has_room_filter ? room_filter : 0;
  int end_room = has_room_filter ? room_filter : room_count - 1;

  for (int room_id = start_room; room_id <= end_room; ++room_id) {
    total_rooms++;
    zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
    room.LoadChests();

    const auto& chests = room.GetChests();
    if (chests.empty()) {
      continue;
    }

    rooms_with_chests++;
    total_chests += static_cast<int>(chests.size());

    formatter.BeginObject();
    formatter.AddField("room_id", absl::StrFormat("0x%02X", room_id));
    formatter.AddField("room_name", zelda3::GetRoomLabel(room_id));
    formatter.AddField("chest_count", static_cast<int>(chests.size()));

    formatter.BeginArray("chests");
    int chest_index = 0;
    for (const auto& chest : chests) {
      formatter.BeginObject();
      formatter.AddField("index", chest_index++);
      formatter.AddHexField("item_id", chest.id, 2);
      formatter.AddField("item_name", zelda3::GetItemReceiptLabel(chest.id));
      formatter.AddField("item_name_source",
                         zelda3::GetItemReceiptLabelSource(chest.id));
      formatter.AddField("is_big_chest", chest.size);
      formatter.EndObject();

      item_counts[chest.id]++;
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginObject("summary");
  formatter.AddField("total_rooms", total_rooms);
  formatter.AddField("rooms_with_chests", rooms_with_chests);
  formatter.AddField("total_chests", total_chests);
  formatter.AddField("unique_items", static_cast<int>(item_counts.size()));

  formatter.BeginArray("duplicate_items");
  for (const auto& [item_id, count] : item_counts) {
    if (count < 2) {
      continue;
    }
    formatter.BeginObject();
    formatter.AddHexField("item_id", item_id, 2);
    formatter.AddField("item_name", zelda3::GetItemReceiptLabel(item_id));
    formatter.AddField("item_name_source",
                       zelda3::GetItemReceiptLabelSource(item_id));
    formatter.AddField("count", count);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();

  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status DungeonGetEntranceCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto entrance_id_str = parser.GetString("entrance").value();
  bool is_spawn_point = parser.HasFlag("spawn");

  int entrance_id;
  if (!ParseHexString(entrance_id_str, &entrance_id)) {
    return absl::InvalidArgumentError(
        "Invalid entrance ID format. Must be hex.");
  }

  if (is_spawn_point) {
    return WriteDungeonSpawnPointReport(rom, entrance_id, formatter, "");
  }

  ASSIGN_OR_RETURN(const auto entrance_layout,
                   zelda3::ResolveEntranceLayout(
                       rom->vector(), zelda3::EntranceLayoutAccess::kInspect));
  const int entrance_count =
      zelda3::ActiveRegularEntranceCount(entrance_layout);
  if (entrance_id < 0 || entrance_id >= entrance_count) {
    return absl::OutOfRangeError("Regular dungeon entrance ID is out of range");
  }
  zelda3::RoomEntrance entrance(rom, static_cast<uint8_t>(entrance_id), false);
  RETURN_IF_ERROR(entrance.load_status());

  formatter.AddField("entrance_id", absl::StrFormat("0x%02X", entrance_id));
  formatter.AddField("is_spawn_point", is_spawn_point);
  formatter.AddField("room_id", absl::StrFormat("0x%04X", entrance.room_));
  formatter.AddField("exit_id", absl::StrFormat("0x%04X", entrance.exit_));

  formatter.BeginObject("position");
  formatter.AddField("x", entrance.x_position_);
  formatter.AddField("y", entrance.y_position_);
  formatter.EndObject();

  formatter.BeginObject("camera");
  formatter.AddField("x", entrance.camera_x_);
  formatter.AddField("y", entrance.camera_y_);
  formatter.AddField("trigger_x", entrance.camera_trigger_x_);
  formatter.AddField("trigger_y", entrance.camera_trigger_y_);
  formatter.EndObject();

  formatter.BeginObject("properties");
  formatter.AddField("blockset", absl::StrFormat("0x%02X", entrance.blockset_));
  formatter.AddField("floor", absl::StrFormat("0x%02X", entrance.floor_));
  formatter.AddField("dungeon_id",
                     absl::StrFormat("0x%02X", entrance.dungeon_id_));
  formatter.AddField("door", absl::StrFormat("0x%02X", entrance.door_));
  formatter.AddField("ladder_bg",
                     absl::StrFormat("0x%02X", entrance.ladder_bg_));
  formatter.AddField("scrolling",
                     absl::StrFormat("0x%02X", entrance.scrolling_));
  formatter.AddField("scroll_quadrant",
                     absl::StrFormat("0x%02X", entrance.scroll_quadrant_));
  formatter.AddField("music", absl::StrFormat("0x%02X", entrance.music_));
  formatter.EndObject();

  formatter.BeginObject("camera_boundaries");
  formatter.AddField("qn",
                     absl::StrFormat("0x%02X", entrance.camera_boundary_qn_));
  formatter.AddField("fn",
                     absl::StrFormat("0x%02X", entrance.camera_boundary_fn_));
  formatter.AddField("qs",
                     absl::StrFormat("0x%02X", entrance.camera_boundary_qs_));
  formatter.AddField("fs",
                     absl::StrFormat("0x%02X", entrance.camera_boundary_fs_));
  formatter.AddField("qw",
                     absl::StrFormat("0x%02X", entrance.camera_boundary_qw_));
  formatter.AddField("fw",
                     absl::StrFormat("0x%02X", entrance.camera_boundary_fw_));
  formatter.AddField("qe",
                     absl::StrFormat("0x%02X", entrance.camera_boundary_qe_));
  formatter.AddField("fe",
                     absl::StrFormat("0x%02X", entrance.camera_boundary_fe_));
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status DungeonExportRoomCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  return WriteSavedRoom(rom, parser, formatter, project_, true);
}

absl::Status DungeonListObjectsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_str = parser.GetString("room").value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
  }

  formatter.BeginObject("Dungeon Room Objects");
  formatter.AddField("room_id", room_id);

  auto fail = [&](const absl::Status& status) {
    formatter.AddField("status", "error");
    formatter.AddField("error", status.ToString());
    formatter.EndObject();
    return status;
  };
  zelda3::DungeonEditorSystem dungeon_editor(rom);
  auto room_or = dungeon_editor.GetRoom(room_id);
  if (!room_or.ok()) {
    return fail(room_or.status());
  }

  auto& room = room_or.value();
  const auto expanded_ctx =
      ResolveExpandedRoomReadContext(*rom, parser, project_);
  const zelda3::ExpandedEntityCatalog* expanded = expanded_ctx.catalog();
  room.SetExpandedEntityCatalog(expanded);
  room.SetExpandedObjectRecordsEnabled(expanded_ctx.expanded_object_records);
  room.LoadObjects();
  if (!room.object_load_status().ok()) {
    return fail(room.object_load_status());
  }

  auto labels_or = LoadRoomObjectLabels(parser, project_);
  if (!labels_or.ok()) {
    return fail(labels_or.status());
  }
  const zelda3::RoomObjectLabelTable* labels = labels_or->get();

  const auto& objects = room.GetTileObjects();
  formatter.AddField("total_objects", static_cast<int>(objects.size()));
  if (labels != nullptr) {
    formatter.AddField("object_labels", labels->source_path());
  }
  if (!labels_or->warning.empty()) {
    formatter.AddField("object_labels_warning", labels_or->warning);
  }
  formatter.AddField("status", "success");

  formatter.BeginArray("objects");
  for (const auto& obj : objects) {
    formatter.BeginObject("");
    formatter.AddField("id", obj.id_);
    formatter.AddField("id_hex", absl::StrFormat("0x%04X", obj.id_));
    const auto name = zelda3::ResolveRoomObjectDisplayName(
        obj, room_id, project_, rom, expanded, labels);
    formatter.AddField("name", name.name);
    formatter.AddField("name_source",
                       zelda3::RoomObjectNameSourceString(name.source));
    if (!name.vanilla_name.empty()) {
      formatter.AddField("vanilla_name", name.vanilla_name);
    }
    formatter.AddField("x", obj.x_);
    formatter.AddField("y", obj.y_);
    formatter.AddField("size", obj.size_);
    formatter.AddField("layer", static_cast<int>(obj.layer_));
    AddExpandedObjectFields(formatter, obj, expanded);
    // Add decoded type info if available
    int type = zelda3::RoomObject::DetermineObjectType((obj.id_ & 0xFF),
                                                       (obj.id_ >> 8));
    formatter.AddField("type", type);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status DungeonObjectExtentsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_str = parser.GetString("room").value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
  }

  formatter.BeginObject("Dungeon Object Extents");
  formatter.AddField("room_id", room_id);
  formatter.AddField("room_id_hex", absl::StrFormat("0x%02X", room_id));
  formatter.AddField("units", "8px_tiles");

  zelda3::DungeonEditorSystem dungeon_editor(rom);
  auto room_or = dungeon_editor.GetRoom(room_id);
  if (!room_or.ok()) {
    formatter.AddField("status", "error");
    formatter.AddField("error", room_or.status().ToString());
    formatter.EndObject();
    return room_or.status();
  }

  auto& room = room_or.value();
  const auto expanded_ctx =
      ResolveExpandedRoomReadContext(*rom, parser, project_);
  const zelda3::ExpandedEntityCatalog* expanded = expanded_ctx.catalog();
  room.SetExpandedEntityCatalog(expanded);
  room.SetExpandedObjectRecordsEnabled(expanded_ctx.expanded_object_records);
  room.LoadObjects();

  const auto& objects = room.GetTileObjects();
  formatter.AddField("total_objects", static_cast<int>(objects.size()));
  formatter.AddField("status", "success");

  auto& dims = zelda3::DimensionService::Get();
  auto& geometry = zelda3::ObjectGeometry::Get();
  // $F7 footprints come from the catalog, not from the wire size nibble.
  zelda3::ExpandedEntityCatalog::ScopedActiveCatalog active_catalog(expanded);

  formatter.BeginArray("objects");
  for (size_t index = 0; index < objects.size(); ++index) {
    const auto& obj = objects[index];
    const auto hit = dims.GetHitTestBounds(obj);
    const int x = std::get<0>(hit);
    const int y = std::get<1>(hit);
    const int w = std::get<2>(hit);
    const int h = std::get<3>(hit);

    formatter.BeginObject("");
    formatter.AddField("index", static_cast<int>(index));
    formatter.AddField("id", obj.id_);
    formatter.AddField("id_hex", absl::StrFormat("0x%03X", obj.id_ & 0xFFF));
    formatter.AddField("size", obj.size_);
    formatter.AddField("layer", static_cast<int>(obj.layer_));
    AddExpandedObjectFields(formatter, obj, expanded);
    formatter.AddField("anchor_x", obj.x_);
    formatter.AddField("anchor_y", obj.y_);
    formatter.AddField("x", x);
    formatter.AddField("y", y);
    formatter.AddField("w", w);
    formatter.AddField("h", h);

    auto geo = geometry.MeasureByObjectId(obj);
    if (geo.ok() && geo->width_tiles > 0 && geo->height_tiles > 0) {
      formatter.AddField("source", "object_geometry");
      formatter.AddField("offset_x", geo->min_x_tiles);
      formatter.AddField("offset_y", geo->min_y_tiles);
    } else {
      const auto fallback = dims.GetDimensions(obj);
      formatter.AddField("source", "dimension_fallback");
      formatter.AddField("offset_x", fallback.offset_x_tiles);
      formatter.AddField("offset_y", fallback.offset_y_tiles);
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status DungeonGetRoomTilesCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_str = parser.GetString("room").value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
  }

  formatter.BeginObject("Dungeon Room Tiles");
  formatter.AddField("room_id", room_id);

  // Use existing dungeon system
  zelda3::DungeonEditorSystem dungeon_editor(rom);
  auto room_or = dungeon_editor.GetRoom(room_id);
  if (!room_or.ok()) {
    formatter.AddField("status", "error");
    formatter.AddField("error", room_or.status().ToString());
    formatter.EndObject();
    return room_or.status();
  }

  auto& room = room_or.value();

  const auto expanded_ctx =
      ResolveExpandedRoomReadContext(*rom, parser, project_);
  room.SetExpandedEntityCatalog(expanded_ctx.catalog());
  room.SetExpandedObjectRecordsEnabled(expanded_ctx.expanded_object_records);
  room.LoadObjects();

  formatter.AddField("room_width", 64);
  formatter.AddField("room_height", 64);
  formatter.AddField("total_tiles", 64 * 64);
  formatter.AddField("has_custom_collision", room.has_custom_collision());
  formatter.AddField("object_count",
                     static_cast<int>(room.GetTileObjects().size()));
  formatter.AddField("status", "success");

  // Emit tile rows as compact hex strings to keep output manageable while still
  // returning deterministic room-tile data.
  formatter.BeginArray("collision_rows");
  const auto& collision = room.custom_collision().tiles;
  for (int y = 0; y < 64; ++y) {
    std::string row;
    row.reserve(64 * 3);
    for (int x = 0; x < 64; ++x) {
      if (!row.empty()) {
        row.push_back(' ');
      }
      absl::StrAppend(&row, absl::StrFormat("%02X", collision[y * 64 + x]));
    }
    formatter.AddArrayItem(row);
  }
  formatter.EndArray();
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status DungeonSetRoomPropertyCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  bool dry_run = parser.HasFlag("dry-run");
  if (!dry_run) {
    if (auto value = parser.GetString("dry-run");
        value && !absl::SimpleAtob(*value, &dry_run)) {
      return absl::InvalidArgumentError("--dry-run expects a boolean");
    }
  }
  auto room_id_str = parser.GetString("room").value();
  auto property = parser.GetString("property").value();
  auto value = parser.GetString("value").value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
  }

  formatter.BeginObject("Dungeon Room Property Set");
  formatter.AddField("room_id", room_id);
  formatter.AddField("property", property);
  formatter.AddField("value", value);
  if (dry_run) {
    formatter.AddField("mode", "dry-run");
  }

  const int room_count = zelda3::ResolveRoomCount(rom->vector());
  if (room_id < 0 || room_id >= room_count) {
    const absl::Status room_status =
        absl::InvalidArgumentError("Invalid room ID");
    formatter.AddField("status", "error");
    formatter.AddField("error", room_status.ToString());
    formatter.EndObject();
    return room_status;
  }

  int parsed_value = 0;
  if (!ParseHexString(value, &parsed_value)) {
    const absl::Status value_status =
        absl::InvalidArgumentError(absl::StrFormat(
            "Invalid value format: %s (expected integer/hex)", value));
    formatter.AddField("status", "error");
    formatter.AddField("error", std::string(value_status.message()));
    formatter.EndObject();
    return value_status;
  }

  formatter.AddField("parsed_value", parsed_value);
  std::string prop = absl::AsciiStrToLower(property);
  // Header bytes 10-13: staircase 1..4 destination rooms. Accept the
  // dungeon-room-header names (stairN_room) and dungeon-room-diff names
  // (staircaseN_room), plus short stairN / staircaseN aliases.
  int stair_index = -1;
  for (int i = 0; i < 4; ++i) {
    const std::string short_name = absl::StrFormat("stair%d", i + 1);
    const std::string long_name = absl::StrFormat("staircase%d", i + 1);
    if (prop == short_name || prop == short_name + "_room" ||
        prop == long_name || prop == long_name + "_room") {
      prop = short_name;
      stair_index = i;
      break;
    }
  }
  const bool is_layout = prop == "layout" || prop == "layout_id";
  const bool is_floor = prop == "floor1" || prop == "floor2";
  const bool is_object_stream_header = is_layout || is_floor;
  const bool is_room_header =
      prop == "palette" || prop == "blockset" || prop == "spriteset" ||
      prop == "effect" || prop == "tag1" || prop == "tag2" ||
      prop == "holewarp" || prop == "dark" || prop == "bg2" || stair_index >= 0;
  const int property_max = is_layout ? 0x07 : (is_floor ? 0x0F : 0xFF);
  const bool native_spriteset =
      prop == "spriteset" && IsNativeDungeonLayout(*rom);
  if ((is_object_stream_header || stair_index >= 0 || native_spriteset) &&
      (parsed_value < 0 || parsed_value > property_max)) {
    const absl::Status property_status =
        absl::InvalidArgumentError(absl::StrFormat(
            "Property %s must be in range 0..%d", property, property_max));
    formatter.AddField("status", "error");
    formatter.AddField("error", std::string(property_status.message()));
    formatter.EndObject();
    return property_status;
  }
  // Header byte 0 bit 0: 1 = dark room (needs the Lamp), 0 = lit.
  if (prop == "dark" && parsed_value != 0 && parsed_value != 1) {
    const absl::Status property_status =
        absl::InvalidArgumentError("Property dark must be 0 (lit) or 1 (dark)");
    formatter.AddField("status", "error");
    formatter.AddField("error", std::string(property_status.message()));
    formatter.EndObject();
    return property_status;
  }
  // Header byte 0 bits 5-7: the BG2 mode. 0 turns the sub-screen off, and the
  // game then treats deep water as a drop to the floor below.
  if (prop == "bg2" && (parsed_value < 0 || parsed_value > 7)) {
    const absl::Status property_status = absl::InvalidArgumentError(
        "Property bg2 must be in range 0..7 (use dark for a dark room)");
    formatter.AddField("status", "error");
    formatter.AddField("error", std::string(property_status.message()));
    formatter.EndObject();
    return property_status;
  }

  std::optional<RoomPropertyManifestContext> manifest_context;
  zelda3::Room::StagedRanges header_ranges;
  zelda3::Room::StagedRanges selector_ranges;
  if (is_object_stream_header || is_room_header) {
    auto context_or =
        LoadRoomPropertyManifestContext(parser, is_object_stream_header);
    if (!context_or.ok()) {
      formatter.AddField("status", "error");
      formatter.AddField("error", std::string(context_or.status().message()));
      formatter.EndObject();
      return context_or.status();
    }
    manifest_context = std::move(context_or).value();
    if (is_room_header && (manifest_context.has_value() || native_spriteset)) {
      auto resolved =
          CollectRoomHeaderWriteRanges(*rom, room_id, native_spriteset);
      if (!resolved.ok()) {
        formatter.AddField("status", "error");
        formatter.AddField("error", std::string(resolved.status().message()));
        formatter.EndObject();
        return resolved.status();
      }
      header_ranges = std::move(resolved).value();
      if (native_spriteset) {
        const uint32_t selector =
            header_ranges.front().first + kSpritesetOffset;
        selector_ranges.emplace_back(selector, selector + 1u);
      }
    }
    if (manifest_context.has_value()) {
      const absl::Status manifest_status =
          is_object_stream_header
              ? ValidateObjectStreamHeaderManifestConflicts(*rom, room_id,
                                                            *manifest_context)
              : ValidateManifestWriteRanges(
                    manifest_context->manifest,
                    native_spriteset ? selector_ranges : header_ranges);
      if (!manifest_status.ok()) {
        formatter.AddField("status", "error");
        formatter.AddField("error", std::string(manifest_status.message()));
        formatter.EndObject();
        return manifest_status;
      }
      formatter.AddField("manifest", *parser.GetString("manifest"));
      if (is_object_stream_header) {
        formatter.AddField("allocator_capability", "copy_on_write");
      }
    }
  }

  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  ScopedRomTransaction transaction(*rom);
  if (prop == "palette") {
    room.SetPalette(static_cast<uint8_t>(parsed_value & 0xFF));
  } else if (prop == "blockset") {
    room.SetBlockset(static_cast<uint8_t>(parsed_value & 0xFF));
  } else if (prop == "spriteset") {
    room.SetSpriteset(static_cast<uint8_t>(parsed_value & 0xFF));
  } else if (is_layout) {
    room.SetLayoutId(static_cast<uint8_t>(parsed_value));
  } else if (prop == "floor1") {
    room.set_floor1(static_cast<uint8_t>(parsed_value));
  } else if (prop == "floor2") {
    room.set_floor2(static_cast<uint8_t>(parsed_value));
  } else if (prop == "effect") {
    room.SetEffect(static_cast<zelda3::EffectKey>(parsed_value & 0xFF));
  } else if (prop == "tag1") {
    room.SetTag1(static_cast<zelda3::TagKey>(parsed_value & 0xFF));
  } else if (prop == "tag2") {
    room.SetTag2(static_cast<zelda3::TagKey>(parsed_value & 0xFF));
  } else if (prop == "holewarp") {
    room.SetHolewarp(static_cast<uint8_t>(parsed_value & 0xFF));
  } else if (stair_index >= 0) {
    // PlanRoomHeaderSave encodes bytes 10-13 from staircase_room(i).
    room.SetStaircaseRoom(stair_index, static_cast<uint8_t>(parsed_value));
  } else if (prop == "dark") {
    // SetBg2 keeps the layer mode bits and updates both dark flags; the
    // header encoder writes bit 0 from them.
    // background2 is the global C typedef from inc/zelda.h, not zelda3::.
    room.SetBg2(parsed_value != 0
                    ? ZELDA3_BG2_DARK_ROOM
                    : static_cast<background2>(room.layer2_mode() & 0x07));
  } else if (prop == "bg2") {
    // Unlike SetBg2, this keeps the dark-room bit.
    room.SetLayer2Mode(static_cast<uint8_t>(parsed_value));
  } else {
    const absl::Status property_status =
        absl::InvalidArgumentError(absl::StrFormat(
            "Unsupported property: %s (supported: palette, blockset, "
            "spriteset, layout, layout_id, floor1, floor2, effect, tag1, "
            "tag2, holewarp, dark, bg2, stair1..stair4, "
            "stair1_room..stair4_room, "
            "staircase1..staircase4, staircase1_room..staircase4_room)",
            property));
    formatter.AddField("status", "error");
    formatter.AddField("error", std::string(property_status.message()));
    formatter.EndObject();
    return property_status;
  }

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  if (IsNativeDungeonLayout(*rom)) {
    formatter.AddField("layout", "native");
    const auto property_value = [&prop,
                                 stair_index](const zelda3::Room& r) -> int {
      if (stair_index >= 0)
        return r.staircase_room(stair_index);
      if (prop == "palette")
        return r.palette();
      if (prop == "blockset")
        return r.blockset();
      if (prop == "spriteset")
        return r.spriteset();
      if (prop == "effect")
        return static_cast<int>(r.effect());
      if (prop == "tag1")
        return static_cast<int>(r.tag1());
      if (prop == "tag2")
        return static_cast<int>(r.tag2());
      if (prop == "holewarp")
        return r.holewarp();
      if (prop == "dark")
        return r.IsLight() ? 1 : 0;  // IsLight() is the bit-0 dark flag
      if (prop == "bg2")
        return r.layer2_mode();
      if (prop == "floor1")
        return r.floor1();
      if (prop == "floor2")
        return r.floor2();
      return r.layout_id();
    };
    const auto* allocator_layout =
        manifest_context.has_value() &&
                manifest_context->allocator_layout.has_value()
            ? &*manifest_context->allocator_layout
            : nullptr;
    const auto baseline = rom->vector();
    auto candidate = baseline;
    auto ranges = is_object_stream_header ? room.StageObjectStreamHeaderSave(
                                                allocator_layout, candidate)
                                          : room.StageRoomHeaderSave(candidate);
    // Use the full encoder as a validation pass only. Require its addresses
    // to agree with strict resolution, even for an unchanged selector.
    if (ranges.ok() && native_spriteset &&
        (*ranges != header_ranges ||
         candidate[selector_ranges.front().first] != parsed_value)) {
      ranges = absl::FailedPreconditionError(
          "Staged spriteset does not match the resolved room header");
    }
    if (ranges.ok() && is_room_header) {
      // The header is re-encoded from decoded fields; refuse if that would
      // change any byte besides the edited field.
      const std::map<std::string, uint32_t> kHeaderOffset = {
          {"palette", 1},  {"blockset", 2}, {"spriteset", kSpritesetOffset},
          {"effect", 4},   {"tag1", 5},     {"tag2", 6},
          {"holewarp", 9}, {"dark", 0},     {"bg2", 0},
          {"stair1", 10},  {"stair2", 11},  {"stair3", 12},
          {"stair4", 13}};
      const uint32_t field_pc = ranges->front().first + kHeaderOffset.at(prop);
      for (size_t pc = 0; pc < candidate.size(); ++pc) {
        if (candidate[pc] != baseline[pc] && pc != field_pc) {
          ranges = absl::FailedPreconditionError(absl::StrFormat(
              "Room header re-encoding would also change byte 0x%06X", pc));
          break;
        }
      }
    }
    if (!ranges.ok()) {
      formatter.AddField("status", "error");
      formatter.AddField("preflight_error",
                         std::string(ranges.status().message()));
      formatter.EndObject();
      return ranges.status();
    }
    const absl::Status native_status = CommitNativeDungeonCandidate(
        rom, baseline, std::move(candidate),
        native_spriteset ? selector_ranges : *ranges,
        manifest_context.has_value() ? &manifest_context->manifest : nullptr,
        !dry_run && !parser.HasFlag("mock-rom"), formatter,
        [&](const std::vector<uint8_t>& image) -> absl::Status {
          Rom scratch;
          Rom::LoadOptions options;
          options.strip_header = false;
          options.load_resource_labels = false;
          RETURN_IF_ERROR(scratch.LoadFromData(image, options));
          if (property_value(zelda3::LoadRoomFromRom(&scratch, room_id)) !=
              property_value(room)) {
            return absl::FailedPreconditionError(
                "Room property does not survive save/reopen");
          }
          if (is_object_stream_header) {
            return CheckReopenedRoomObjects(image, room_id, room);
          }
          return absl::OkStatus();
        });
    if (native_status.ok()) {
      if (dry_run) {
        formatter.AddField("save_status", "dry-run-skipped");
      }
      transaction.Commit();
    }
    formatter.AddField("status", native_status.ok() ? "success" : "error");
    formatter.EndObject();
    return native_status;
  }

  const absl::Status write_status =
      is_object_stream_header
          ? room.SaveObjectStreamHeader(
                manifest_context.has_value() &&
                        manifest_context->allocator_layout.has_value()
                    ? &*manifest_context->allocator_layout
                    : nullptr)
          : room.SaveRoomHeader();
  if (!write_status.ok()) {
    formatter.AddField("status", "error");
    formatter.AddField("write_error", std::string(write_status.message()));
    formatter.EndObject();
    return write_status;
  }

  if (dry_run) {
    // The legacy serializers operate on the caller's buffer. Roll back the
    // staged edit and original dirty state before returning its preview.
    transaction.Rollback();
    formatter.AddField("preflight_status", "passed");
    formatter.AddField("save_status", "dry-run-skipped");
  } else if (parser.HasFlag("mock-rom")) {
    transaction.Commit();
    formatter.AddField("save_status", "mock-rom-skipped");
  } else {
    Rom::SaveSettings save_settings;
    save_settings.require_backup = true;
    const absl::Status save_status = rom->SaveToFile(save_settings);
    if (!save_status.ok()) {
      formatter.AddField("status", "error");
      formatter.AddField("save_error", std::string(save_status.message()));
      formatter.EndObject();
      return save_status;
    }
    transaction.Commit();
    formatter.AddField("save_status", "saved");
  }
  formatter.AddField("status", "success");
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status DungeonRoomHeaderCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_str = parser.GetString("room").value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
  }

  const int room_count = zelda3::ResolveRoomCount(rom->vector());
  if (room_id < 0 || room_id >= room_count) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Dungeon room ID must be in 0x000..0x%03X", room_count - 1));
  }

  // The inspector must agree with the sprite catalog and the editor about
  // which bank, slot and full 14-byte span belong to this room.
  ASSIGN_OR_RETURN(const auto slot,
                   zelda3::ResolveRoomHeaderSlot(rom->vector(), room_id));
  ASSIGN_OR_RETURN(const auto word, rom->ReadWord(slot.slot_pc));
  const auto header = zelda3::ResolveRoomHeaderPc(rom->vector(), room_id);
  const uint32_t room_header_addr =
      (static_cast<uint32_t>(slot.bank) << 16) | word;
  const bool v2 = zelda3::Oosr2RoomInspection::HasDescriptor(rom->vector());
  const int table_index = v2 && room_id >= zelda3::kOosrV2RoomBase
                              ? room_id - zelda3::kOosrV2RoomBase
                              : room_id;
  const uint32_t header_pointer_pc = slot.slot_pc - table_index * 2;
  uint32_t header_pointer = PcToSnes(header_pointer_pc);
  if (!v2) {
    // Preserve the original bank alias for debugging legacy operands.
    ASSIGN_OR_RETURN(header_pointer, rom->ReadLong(zelda3::kRoomHeaderPointer));
  }

  formatter.BeginObject("Room Header Debug");
  formatter.AddField("room_id", room_id);
  formatter.AddHexField("room_id_hex", room_id, 2);

  // Show ROM address constants
  formatter.BeginObject("rom_addresses");
  formatter.AddHexField("kRoomHeaderPointer", zelda3::kRoomHeaderPointer, 4);
  formatter.AddHexField("kRoomHeaderPointerBank",
                        zelda3::kRoomHeaderPointerBank, 4);
  formatter.EndObject();

  formatter.BeginObject("pointer_table");
  formatter.AddHexField("snes_address", header_pointer, 6);
  formatter.AddHexField("pc_address", header_pointer_pc, 6);
  formatter.EndObject();

  formatter.BeginObject("room_header_address");
  formatter.AddHexField("table_offset_pc", slot.slot_pc, 6);
  formatter.AddHexField("snes_address", room_header_addr, 6);
  if (header.ok()) {
    formatter.AddHexField("pc_address", *header, 6);
  }
  formatter.EndObject();

  // Read and display raw header bytes (14 bytes)
  formatter.BeginArray("raw_bytes");
  if (header.ok()) {
    for (int i = 0; i < 14; ++i) {
      formatter.AddArrayItem(
          absl::StrFormat("0x%02X", rom->data()[*header + i]));
    }
  }
  formatter.EndArray();

  // Decode the header bytes
  if (header.ok()) {
    const uint32_t room_header_pc = *header;
    uint8_t byte0 = rom->data()[room_header_pc];
    uint8_t byte1 = rom->data()[room_header_pc + 1];
    uint8_t byte2 = rom->data()[room_header_pc + 2];
    uint8_t byte3 = rom->data()[room_header_pc + 3];

    formatter.BeginObject("decoded");
    formatter.AddField("bg2", (byte0 >> 5) & 0x07);
    formatter.AddField("collision", (byte0 >> 2) & 0x07);
    // Header byte0 bit0 set means the room is DARK (needs the lamp).
    formatter.AddField("is_dark", (byte0 & 0x01) != 0);
    // Deprecated: same value as is_dark despite the name. Kept so existing
    // consumers keep parsing; read is_dark instead.
    formatter.AddField("is_light", (byte0 & 0x01) == 1);
    formatter.AddField("is_light_deprecated",
                       "is_light is the dark bit; use is_dark");
    // This is the full 8-bit palette-set ID. Values 0x40-0x47 are valid;
    // masking to six bits silently aliases them to the wrong palette set.
    formatter.AddField("palette", byte1);
    formatter.AddField("blockset", byte2);
    formatter.AddField("spriteset", byte3);
    formatter.AddField("effect", rom->data()[room_header_pc + 4]);
    formatter.AddField("tag1", rom->data()[room_header_pc + 5]);
    formatter.AddField("tag2", rom->data()[room_header_pc + 6]);
    formatter.AddField("holewarp", rom->data()[room_header_pc + 9]);
    formatter.AddField("stair1_room", rom->data()[room_header_pc + 10]);
    formatter.AddField("stair2_room", rom->data()[room_header_pc + 11]);
    formatter.AddField("stair3_room", rom->data()[room_header_pc + 12]);
    formatter.AddField("stair4_room", rom->data()[room_header_pc + 13]);
    // The fields above are raw header bytes. The game keeps the current
    // room's high byte ($A1), so report the room each byte leads to.
    formatter.AddHexField("holewarp_destination_room",
                          zelda3::ResolveHeaderDestinationRoom(
                              room_id, rom->data()[room_header_pc + 9]),
                          3);
    for (int slot = 0; slot < 4; ++slot) {
      formatter.AddHexField(
          absl::StrFormat("stair%d_destination_room", slot + 1),
          zelda3::ResolveHeaderDestinationRoom(
              room_id, rom->data()[room_header_pc + 10 + slot]),
          3);
    }
    formatter.EndObject();
  } else {
    formatter.AddField("error", word == 0 ? "Room header pointer is absent"
                                          : "Room header address out of range");
  }

  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status DungeonGenerateTrackCollisionCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  // Build generator options (shared by single and batch modes)
  zelda3::GeneratorOptions options;

  // Parse --promote-switch X,Y pairs (space or ';' separated). Coordinates are
  // decimal 8px collision cells like every other track command; a 0x prefix
  // selects hex. Malformed pairs fail instead of being dropped.
  auto switch_str = parser.GetString("promote-switch");
  if (switch_str.has_value()) {
    for (absl::string_view pair : absl::StrSplit(
             switch_str.value(), absl::ByAnyChar(" ;"), absl::SkipEmpty())) {
      std::vector<std::string> coords =
          absl::StrSplit(pair, ',', absl::SkipEmpty());
      int sx = 0;
      int sy = 0;
      if (coords.size() != 2 || !ParseTrackCellCoord(coords[0], &sx) ||
          !ParseTrackCellCoord(coords[1], &sy)) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Invalid --promote-switch pair '%s'; expected X,Y", pair));
      }
      options.switch_promotions.emplace_back(sx, sy);
    }
  }

  bool do_write = parser.HasFlag("write");
  bool do_preserve_stops = parser.HasFlag("preserve-stops");
  bool do_visualize = parser.HasFlag("visualize");

  // Determine room list: --rooms (batch) or --room (single)
  std::vector<int> room_ids;
  auto rooms_arg = parser.GetString("rooms");
  auto room_arg = parser.GetString("room");

  if (rooms_arg.has_value()) {
    // Batch mode: parse comma-separated hex room IDs
    for (absl::string_view token :
         absl::StrSplit(rooms_arg.value(), ',', absl::SkipEmpty())) {
      int rid;
      std::string token_str(token);
      if (!ParseHexString(token_str, &rid)) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Invalid room ID '%s' in --rooms list. Must be hex.", token_str));
      }
      room_ids.push_back(rid);
    }
    if (room_ids.empty()) {
      return absl::InvalidArgumentError("--rooms list is empty.");
    }
  } else if (room_arg.has_value()) {
    // Single room mode (backwards compatible)
    int rid;
    if (!ParseHexString(room_arg.value(), &rid)) {
      return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
    }
    room_ids.push_back(rid);
  } else {
    return absl::InvalidArgumentError("Either --room or --rooms is required.");
  }

  bool is_batch = room_ids.size() > 1;
  if (is_batch && !options.switch_promotions.empty()) {
    return absl::InvalidArgumentError(
        "--promote-switch names cells in one room; use it with --room");
  }
  std::unique_ptr<ScopedRomTransaction> transaction;
  if (do_write) {
    transaction = std::make_unique<ScopedRomTransaction>(*rom);
  }

  if (is_batch) {
    // Batch mode: aggregate results with per-room detail
    formatter.BeginObject("Batch Track Collision Generation");
    formatter.AddField("mode", do_write ? "write" : "dry-run");
    formatter.AddField("room_count", static_cast<int>(room_ids.size()));

    int total_tiles = 0;
    int total_stops = 0;
    int total_corners = 0;
    int total_switches = 0;
    int rooms_succeeded = 0;

    formatter.BeginArray("rooms");
    for (int room_id : room_ids) {
      zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
      room.LoadObjects();

      auto result = zelda3::GenerateTrackCollision(&room, options);
      if (!result.ok()) {
        // Stop on first error and report which room failed
        formatter.EndArray();
        formatter.AddHexField("failed_room", room_id, 3);
        formatter.AddField("error", std::string(result.status().message()));
        formatter.EndObject();
        return absl::InternalError(
            absl::StrFormat("Generation failed for room 0x%03X: %s", room_id,
                            result.status().message()));
      }

      if (do_preserve_stops && do_write) {
        auto existing = zelda3::LoadCustomCollisionMap(rom, room_id);
        if (existing.ok() && existing->has_data) {
          MergeStopTiles(*existing, result->collision_map);
        }
      }

      formatter.BeginObject();
      formatter.AddHexField("room_id", room_id, 3);
      formatter.AddField("tiles_generated", result->tiles_generated);
      formatter.AddField("stop_count", result->stop_count);
      formatter.AddField("corner_count", result->corner_count);
      formatter.AddField("switch_count", result->switch_count);
      if (do_preserve_stops) {
        formatter.AddField("stops_preserved", true);
      }

      if (do_visualize) {
        formatter.AddField("visualization", result->ascii_visualization);
      }

      if (do_write) {
        auto write_status =
            zelda3::WriteTrackCollision(rom, room_id, result->collision_map);
        if (!write_status.ok()) {
          // Stop on first write error
          formatter.AddField("write_error",
                             std::string(write_status.message()));
          formatter.EndObject();
          formatter.EndArray();
          formatter.EndObject();
          return absl::Status(
              write_status.code(),
              absl::StrFormat("Write failed for room 0x%03X: %s", room_id,
                              write_status.message()));
        }
        formatter.AddField("write_status", "success");
      }

      total_tiles += result->tiles_generated;
      total_stops += result->stop_count;
      total_corners += result->corner_count;
      total_switches += result->switch_count;
      rooms_succeeded++;

      formatter.EndObject();
    }
    formatter.EndArray();

    // Save ROM once after all rooms are written
    if (do_write) {
      auto save_status = SaveTrackCollisionRom(rom, parser, formatter);
      if (!save_status.ok()) {
        formatter.EndObject();
        return save_status;
      }
      transaction->Commit();
    }

    // Aggregated totals
    formatter.BeginObject("totals");
    formatter.AddField("rooms_succeeded", rooms_succeeded);
    formatter.AddField("tiles_generated", total_tiles);
    formatter.AddField("stop_count", total_stops);
    formatter.AddField("corner_count", total_corners);
    formatter.AddField("switch_count", total_switches);
    formatter.EndObject();

    formatter.EndObject();
  } else {
    // Single room mode (original behavior, backwards compatible)
    int room_id = room_ids[0];

    zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
    room.LoadObjects();

    auto result = zelda3::GenerateTrackCollision(&room, options);
    if (!result.ok()) {
      return result.status();
    }

    if (do_preserve_stops && do_write) {
      auto existing = zelda3::LoadCustomCollisionMap(rom, room_id);
      if (existing.ok() && existing->has_data) {
        MergeStopTiles(*existing, result->collision_map);
      }
    }

    formatter.BeginObject("Track Collision Generation");
    formatter.AddHexField("room_id", room_id, 3);
    formatter.AddField("tiles_generated", result->tiles_generated);
    formatter.AddField("stop_count", result->stop_count);
    formatter.AddField("corner_count", result->corner_count);
    formatter.AddField("switch_count", result->switch_count);
    formatter.AddField("mode", do_write ? "write" : "dry-run");
    if (do_preserve_stops) {
      formatter.AddField("stops_preserved", true);
    }
    ReportExistingCollisionDelta(rom, room_id, result->collision_map,
                                 formatter);
    if (auto status =
            RequireSwitchPromotionsMatched(room_id, *result, formatter);
        !status.ok()) {
      formatter.AddField("error", std::string(status.message()));
      formatter.EndObject();
      return status;
    }

    if (do_visualize || !do_write) {
      formatter.AddField("visualization", result->ascii_visualization);
    }

    if (do_write) {
      auto write_status =
          zelda3::WriteTrackCollision(rom, room_id, result->collision_map);
      if (!write_status.ok()) {
        formatter.AddField("write_error", std::string(write_status.message()));
        formatter.EndObject();
        return write_status;
      } else {
        formatter.AddField("write_status", "success");
        auto save_status = SaveTrackCollisionRom(rom, parser, formatter);
        if (!save_status.ok()) {
          formatter.EndObject();
          return save_status;
        }
        transaction->Commit();
      }
    }

    formatter.EndObject();
  }

  return absl::OkStatus();
}

namespace {

absl::StatusOr<uint8_t> ParseTrackCellType(absl::string_view spec,
                                           uint8_t current_value,
                                           bool current_override) {
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(spec));
  if (lower == "switch") {
    const uint8_t sw =
        current_override ? zelda3::MinecartSwitchForCorner(current_value) : 0;
    if (sw == 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "--type switch promotes a corner ($B2-$B5) override; the cell holds "
          "%s. Pass an explicit 0xD0..0xD3",
          current_override ? absl::StrFormat("0x%02X", current_value)
                           : std::string("no override")));
    }
    return sw;
  }
  int value = 0;
  if (!ParseHexString(lower, &value) || value < 0 || value > 0xFF) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid --type '%s'; use switch or a hex rail value", spec));
  }
  return static_cast<uint8_t>(value);
}

void AddTrackCellJson(resources::OutputFormatter& formatter, int offset,
                      const zelda3::CustomCollisionMap& before,
                      const zelda3::CustomCollisionMap& after) {
  formatter.BeginObject();
  formatter.AddField("x", offset % 64);
  formatter.AddField("y", offset / 64);
  formatter.AddField("offset", offset);
  formatter.AddField("before_override", before.HasOverride(offset));
  formatter.AddHexField("before", before.tiles[offset], 2);
  formatter.AddField("after_override", after.HasOverride(offset));
  formatter.AddHexField("after", after.tiles[offset], 2);
  formatter.EndObject();
}

}  // namespace

absl::Status DungeonSetTrackCellCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  const bool do_write = parser.HasFlag("write");
  if (do_write && parser.HasFlag("dry-run")) {
    return absl::InvalidArgumentError("Pass --dry-run or --write, not both");
  }
  int room_id = 0;
  if (!ParseHexString(parser.GetString("room").value(), &room_id) ||
      room_id < 0 || room_id >= zelda3::kNumberOfRooms) {
    return absl::InvalidArgumentError("Invalid --room; expected a hex room ID");
  }
  int x = 0;
  int y = 0;
  if (!ParseTrackCellCoord(parser.GetString("x").value(), &x) ||
      !ParseTrackCellCoord(parser.GetString("y").value(), &y)) {
    return absl::InvalidArgumentError(
        "Invalid --x/--y; expected decimal collision cells (0..63)");
  }
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));

  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadObjects();
  room.LoadSprites();
  ASSIGN_OR_RETURN(const auto before_map,
                   zelda3::LoadCustomCollisionMap(rom, room_id));
  room.custom_collision() = before_map;

  uint8_t current_value = 0;
  bool current_override = false;
  if (x >= 0 && x < 64 && y >= 0 && y < 64) {
    const int offset = y * 64 + x;
    current_override = before_map.HasOverride(offset);
    current_value = before_map.tiles[offset];
  }
  ASSIGN_OR_RETURN(const uint8_t new_value,
                   ParseTrackCellType(parser.GetString("type").value(),
                                      current_value, current_override));
  ASSIGN_OR_RETURN(const auto plan,
                   zelda3::PlanSetTrackCell(room, x, y, new_value));

  // The plan must change at most the requested cell; anything else is a bug.
  const std::vector<int> planned =
      DiffCollisionCells(before_map, plan.collision_after);
  if (planned.size() > 1 ||
      (planned.size() == 1 && planned.front() != y * 64 + x)) {
    return absl::InternalError("Track cell plan touched other cells");
  }

  formatter.BeginObject("Set Track Cell");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("x", x);
  formatter.AddField("y", y);
  formatter.AddHexField("old_tile", plan.old_value, 2);
  formatter.AddField("old_override", plan.old_override);
  formatter.AddField("old_kind",
                     plan.old_override
                         ? zelda3::MinecartTrackTileKind(plan.old_value)
                         : "drawn_track_only");
  formatter.AddHexField("new_tile", plan.new_value, 2);
  formatter.AddField("new_kind", zelda3::MinecartTrackTileKind(plan.new_value));
  formatter.AddField("changed", plan.changed);
  const auto add_ports = [&formatter](const char* name, uint8_t ports) {
    formatter.BeginArray(name);
    for (uint8_t dir : {zelda3::kMinecartDirNorth, zelda3::kMinecartDirSouth,
                        zelda3::kMinecartDirWest, zelda3::kMinecartDirEast}) {
      if ((ports & dir) != 0) {
        formatter.AddArrayItem(zelda3::MinecartDirName(dir));
      }
    }
    formatter.EndArray();
  };
  add_ports("drawn_ports", plan.drawn_ports);
  add_ports("required_ports", plan.required_ports);
  add_ports("connected_ports", plan.connected_ports);
  if (zelda3::IsMinecartSwitchTile(plan.new_value)) {
    formatter.AddField("switch_track_sprite", plan.switch_track_sprite);
  }
  formatter.AddField("cells_changed", static_cast<int>(planned.size()));
  formatter.BeginArray("diff");
  for (int offset : planned) {
    AddTrackCellJson(formatter, offset, before_map, plan.collision_after);
  }
  formatter.EndArray();
  formatter.BeginArray("warnings");
  for (const auto& warning : plan.warnings) {
    formatter.AddArrayItem(warning);
  }
  formatter.EndArray();

  if (do_write && plan.changed) {
    ScopedRomTransaction transaction(*rom);
    auto write_status =
        zelda3::WriteTrackCollision(rom, room_id, plan.collision_after);
    if (!write_status.ok()) {
      formatter.AddField("write_error", std::string(write_status.message()));
      formatter.EndObject();
      return write_status;
    }
    // Reopen from the mutated image: exactly the requested cell may differ.
    auto reopened = zelda3::LoadCustomCollisionMap(rom, room_id);
    if (!reopened.ok()) {
      formatter.EndObject();
      return reopened.status();
    }
    const std::vector<int> readback = DiffCollisionCells(before_map, *reopened);
    formatter.AddField("readback_cells_changed",
                       static_cast<int>(readback.size()));
    if (readback != planned) {
      formatter.EndObject();
      return absl::InternalError(absl::StrFormat(
          "Readback changed %d cell(s); expected exactly the requested cell",
          static_cast<int>(readback.size())));
    }
    auto save_status = SaveTrackCollisionRom(rom, parser, formatter);
    if (!save_status.ok()) {
      formatter.EndObject();
      return save_status;
    }
    transaction.Commit();
    formatter.AddField("write_status", "success");
  }

  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
