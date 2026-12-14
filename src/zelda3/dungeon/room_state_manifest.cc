#include "zelda3/dungeon/room_state_manifest.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#include <tuple>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "rom/rom.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/room.h"

#if defined(YAZE_WITH_JSON)
#include "nlohmann/json.hpp"
#endif

namespace yaze::zelda3 {

namespace {

constexpr size_t kMaxManifestBytes = 1024 * 1024;
constexpr size_t kMaxStateFileBytes = 64 * 1024;

std::vector<std::string> NormalizedLowerPathComponents(
    const std::filesystem::path& path) {
  std::string raw = path.string();
  std::replace(raw.begin(), raw.end(), '\\', '/');
  const std::filesystem::path normalized =
      std::filesystem::path(raw).lexically_normal();
  std::vector<std::string> parts;
  for (const auto& component : normalized) {
    const std::string text = component.string();
    if (text.empty() || text == "." || text == "/") {
      continue;
    }
    parts.push_back(absl::AsciiStrToLower(text));
  }
  return parts;
}

std::string StatePrefix(int room_id, std::string_view state_name) {
  return absl::StrFormat("room 0x%02X state '%s'", room_id, state_name);
}

bool IsValidStateName(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  return std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-';
  });
}

// A state file path stays inside the root: relative, no "..", no drive.
bool IsSafeRelativePath(const std::string& text) {
  if (text.empty()) {
    return false;
  }
  const std::filesystem::path path(text);
  if (path.is_absolute() || path.has_root_name() || path.has_root_directory()) {
    return false;
  }
  for (const auto& part : path) {
    if (part == "..") {
      return false;
    }
  }
  return true;
}

absl::StatusOr<std::vector<uint8_t>> ReadSmallFile(
    const std::filesystem::path& path, size_t max_bytes) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return absl::NotFoundError(
        absl::StrFormat("file not found: %s", path.string()));
  }
  const auto size = std::filesystem::file_size(path, ec);
  if (ec) {
    return absl::UnavailableError(
        absl::StrFormat("cannot read size of %s", path.string()));
  }
  if (size > max_bytes) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s is %d bytes; limit is %d", path.string(), size, max_bytes));
  }
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open()) {
    return absl::UnavailableError(
        absl::StrFormat("cannot open %s", path.string()));
  }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  if (bytes.size() != size) {
    return absl::DataLossError(
        absl::StrFormat("short read of %s", path.string()));
  }
  return bytes;
}

#if defined(YAZE_WITH_JSON)
using Json = nlohmann::json;

absl::Status CheckKeys(const Json& value, std::string_view where,
                       std::initializer_list<std::string_view> required,
                       std::initializer_list<std::string_view> optional) {
  if (!value.is_object()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be an object", where));
  }
  for (const auto& key : required) {
    if (!value.contains(std::string(key))) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s is missing '%s'", where, key));
    }
  }
  for (auto it = value.begin(); it != value.end(); ++it) {
    const std::string& key = it.key();
    const bool known =
        std::find(required.begin(), required.end(), key) != required.end() ||
        std::find(optional.begin(), optional.end(), key) != optional.end();
    if (!known) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s has unknown key '%s'", where, key));
    }
  }
  return absl::OkStatus();
}

// Accepts a JSON integer or a string such as "0x25" or "37".
std::optional<uint32_t> ParseUnsigned(const Json& value) {
  if (value.is_number_unsigned()) {
    const auto parsed = value.get<uint64_t>();
    if (parsed > std::numeric_limits<uint32_t>::max()) {
      return std::nullopt;
    }
    return static_cast<uint32_t>(parsed);
  }
  if (value.is_number_integer()) {
    const auto parsed = value.get<int64_t>();
    if (parsed < 0 || parsed > std::numeric_limits<uint32_t>::max()) {
      return std::nullopt;
    }
    return static_cast<uint32_t>(parsed);
  }
  if (value.is_string()) {
    const std::string text = value.get<std::string>();
    if (text.empty() || text[0] == '-' || text[0] == '+') {
      return std::nullopt;
    }
    try {
      size_t used = 0;
      const unsigned long long parsed = std::stoull(text, &used, 0);
      if (used == text.size() &&
          parsed <= std::numeric_limits<uint32_t>::max()) {
        return static_cast<uint32_t>(parsed);
      }
    } catch (...) {}
  }
  return std::nullopt;
}

absl::StatusOr<std::string> OptionalString(const Json& value,
                                           std::string_view where,
                                           const char* key) {
  if (!value.contains(key)) {
    return std::string();
  }
  if (!value[key].is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s '%s' must be a string", where, key));
  }
  return value[key].get<std::string>();
}

absl::StatusOr<RoomStateSource> ParseSource(const Json& value,
                                            std::string_view where) {
  RoomStateSource source;
  if (value.is_string()) {
    if (value.get<std::string>() != "native") {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s must be \"native\" or an object with 'file'", where));
    }
    return source;
  }
  if (auto status = CheckKeys(value, where, {"file"}, {}); !status.ok()) {
    return status;
  }
  if (!value["file"].is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s 'file' must be a string", where));
  }
  source.native = false;
  source.file = value["file"].get<std::string>();
  if (!IsSafeRelativePath(source.file)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s 'file' must be a relative path without '..': '%s'",
                        where, source.file));
  }
  if (IsBuildGeneratedRoomStatePath(source.file)) {
    source.build_generated = true;
    source.build_producer = BuildGeneratedRoomStateProducer(source.file);
  }
  return source;
}

absl::StatusOr<RoomStateCondition> ParseCondition(const Json& value,
                                                  std::string_view where) {
  if (auto status =
          CheckKeys(value, where, {"address", "mask", "set"}, {"symbol"});
      !status.ok()) {
    return status;
  }
  RoomStateCondition condition;
  const auto address = ParseUnsigned(value["address"]);
  if (!address.has_value() || *address > 0xFFFFFF) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s 'address' must be a 24-bit address", where));
  }
  const auto mask = ParseUnsigned(value["mask"]);
  if (!mask.has_value() || *mask == 0 || *mask > 0xFF) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s 'mask' must be a non-zero byte", where));
  }
  if (!value["set"].is_boolean()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s 'set' must be true or false", where));
  }
  condition.address = *address;
  condition.mask = static_cast<uint8_t>(*mask);
  condition.set = value["set"].get<bool>();
  auto symbol = OptionalString(value, where, "symbol");
  if (!symbol.ok()) {
    return symbol.status();
  }
  condition.symbol = std::move(*symbol);
  return condition;
}

absl::StatusOr<RoomStateDefinition> ParseState(const Json& value, int room_id) {
  const std::string room_where = absl::StrFormat("room 0x%02X state", room_id);
  if (auto status =
          CheckKeys(value, room_where, {"name", "when", "objects", "collision"},
                    {"label", "note"});
      !status.ok()) {
    return status;
  }
  if (!value["name"].is_string() ||
      !IsValidStateName(value["name"].get<std::string>())) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s 'name' must match [a-z0-9_-]+", room_where));
  }
  RoomStateDefinition state;
  state.name = value["name"].get<std::string>();
  const std::string where = StatePrefix(room_id, state.name);

  auto label = OptionalString(value, where, "label");
  if (!label.ok()) {
    return label.status();
  }
  state.label = std::move(*label);
  auto note = OptionalString(value, where, "note");
  if (!note.ok()) {
    return note.status();
  }
  state.note = std::move(*note);

  if (!value["when"].is_array()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s: 'when' must be an array", where));
  }
  for (const auto& item : value["when"]) {
    auto condition = ParseCondition(item, where + " condition");
    if (!condition.ok()) {
      return condition.status();
    }
    state.when.push_back(std::move(*condition));
  }

  auto objects = ParseSource(value["objects"], where + " objects");
  if (!objects.ok()) {
    return objects.status();
  }
  state.objects = std::move(*objects);
  auto collision = ParseSource(value["collision"], where + " collision");
  if (!collision.ok()) {
    return collision.status();
  }
  state.collision = std::move(*collision);
  return state;
}
#endif  // YAZE_WITH_JSON

}  // namespace

bool IsBuildGeneratedRoomStatePath(const std::filesystem::path& path) {
  const auto parts = NormalizedLowerPathComponents(path);
  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    if (parts[i] == "dungeons" && parts[i + 1] == "generated") {
      return true;
    }
  }
  return false;
}

std::string BuildGeneratedRoomStateProducer(const std::filesystem::path& path) {
  const auto parts = NormalizedLowerPathComponents(path);
  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    if (parts[i] == "dungeons" && parts[i + 1] == "generated") {
      if (i + 2 < parts.size() && parts[i + 2] == "d4_water") {
        return "z3ed dungeon-room-states-derive --rom=<saved base ROM> "
               "--root=<project root> "
               "--output=<project root>/Dungeons/generated "
               "(or Scripts/Build/build_rom.sh)";
      }
      return "Scripts/Build/build_rom.sh";
    }
  }
  return "";
}

const RoomStateDefinition* RoomStateSet::FindState(
    std::string_view name) const {
  for (const auto& state : states) {
    if (state.name == name) {
      return &state;
    }
  }
  return nullptr;
}

const RoomStateSet* RoomStateManifest::FindRoom(int room_id) const {
  for (const auto& room : rooms) {
    if (room.room_id == room_id) {
      return &room;
    }
  }
  return nullptr;
}

absl::StatusOr<RoomStateManifest> ParseRoomStateManifest(
    std::string_view json_text) {
#if !defined(YAZE_WITH_JSON)
  (void)json_text;
  return absl::UnimplementedError(
      "JSON support not enabled. Build with -DYAZE_WITH_JSON=ON");
#else
  const Json root = Json::parse(json_text, nullptr, false);
  if (root.is_discarded()) {
    return absl::InvalidArgumentError("room-state manifest is not valid JSON");
  }
  if (auto status = CheckKeys(root, "room-state manifest", {"version", "rooms"},
                              {"description", "source"});
      !status.ok()) {
    return status;
  }
  if (!root["version"].is_number_integer() ||
      root["version"].get<int64_t>() != kRoomStateManifestVersion) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "unsupported room-state manifest version; this build reads version %d",
        kRoomStateManifestVersion));
  }

  RoomStateManifest manifest;
  auto description = OptionalString(root, "room-state manifest", "description");
  if (!description.ok()) {
    return description.status();
  }
  manifest.description = std::move(*description);
  auto source = OptionalString(root, "room-state manifest", "source");
  if (!source.ok()) {
    return source.status();
  }
  manifest.source = std::move(*source);

  if (!root["rooms"].is_array()) {
    return absl::InvalidArgumentError(
        "room-state manifest 'rooms' must be an array");
  }
  for (const auto& room_value : root["rooms"]) {
    if (auto status = CheckKeys(room_value, "room-state manifest room",
                                {"room_id", "states"}, {"label"});
        !status.ok()) {
      return status;
    }
    const auto room_id = ParseUnsigned(room_value["room_id"]);
    if (!room_id.has_value() ||
        *room_id >= static_cast<uint32_t>(kNumberOfRooms)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "room-state manifest 'room_id' must be below 0x%X", kNumberOfRooms));
    }
    RoomStateSet room;
    room.room_id = static_cast<int>(*room_id);
    if (manifest.FindRoom(room.room_id) != nullptr) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "room 0x%02X is listed twice in the room-state manifest",
          room.room_id));
    }
    const std::string room_where = absl::StrFormat("room 0x%02X", room.room_id);
    auto label = OptionalString(room_value, room_where, "label");
    if (!label.ok()) {
      return label.status();
    }
    room.label = std::move(*label);

    if (!room_value["states"].is_array() || room_value["states"].empty()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s 'states' must be a non-empty array", room_where));
    }
    for (const auto& state_value : room_value["states"]) {
      auto state = ParseState(state_value, room.room_id);
      if (!state.ok()) {
        return state.status();
      }
      if (room.FindState(state->name) != nullptr) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s is listed twice", StatePrefix(room.room_id, state->name)));
      }
      room.states.push_back(std::move(*state));
    }
    manifest.rooms.push_back(std::move(room));
  }
  return manifest;
#endif
}

absl::StatusOr<RoomStateManifest> LoadRoomStateManifestFile(
    const std::filesystem::path& path) {
  auto bytes = ReadSmallFile(path, kMaxManifestBytes);
  if (!bytes.ok()) {
    return absl::Status(
        bytes.status().code(),
        absl::StrFormat("room-state manifest: %s", bytes.status().message()));
  }
  auto manifest = ParseRoomStateManifest(std::string_view(
      reinterpret_cast<const char*>(bytes->data()), bytes->size()));
  if (!manifest.ok()) {
    return absl::Status(
        manifest.status().code(),
        absl::StrFormat("%s: %s", path.string(), manifest.status().message()));
  }
  return manifest;
}

absl::StatusOr<std::vector<RoomStateCollisionRun>> DecodeRoomStateCollisionRuns(
    absl::Span<const uint8_t> bytes) {
  std::vector<RoomStateCollisionRun> runs;
  std::bitset<kRoomCollisionBytes> written;
  size_t cursor = 0;
  while (true) {
    if (cursor + 2 > bytes.size()) {
      return absl::InvalidArgumentError("collision run list has no terminator");
    }
    const uint16_t offset =
        static_cast<uint16_t>(bytes[cursor] | (bytes[cursor + 1] << 8));
    if (offset == 0xFFFF) {
      if (cursor + 2 != bytes.size()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("collision run list has %d trailing bytes",
                            bytes.size() - cursor - 2));
      }
      return runs;
    }
    if (cursor + 4 > bytes.size()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("collision run at byte %d is truncated", cursor));
    }
    const uint8_t count = bytes[cursor + 2];
    const uint8_t value = bytes[cursor + 3];
    if (count == 0 ||
        static_cast<size_t>(offset) + count > kRoomCollisionBytes) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "collision run at byte %d (offset %d, count %d) is outside the two "
          "room maps",
          cursor, offset, count));
    }
    for (size_t cell = offset; cell < static_cast<size_t>(offset) + count;
         ++cell) {
      if (written.test(cell)) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "collision run at byte %d writes cell %d twice", cursor, cell));
      }
      written.set(cell);
    }
    runs.push_back({offset, count, value});
    cursor += 4;
  }
}

int RoomStateCollisionCellCount(
    const std::vector<RoomStateCollisionRun>& runs) {
  int cells = 0;
  for (const auto& run : runs) {
    cells += run.count;
  }
  return cells;
}

namespace {

absl::StatusOr<ResolvedRoomState> ResolveRoomStateImpl(
    const RoomStateManifest& manifest, int room_id, std::string_view state_name,
    const std::filesystem::path& root, bool resolve_collision) {
  const std::string prefix = StatePrefix(room_id, state_name);
  const RoomStateSet* room = manifest.FindRoom(room_id);
  if (room == nullptr) {
    return absl::NotFoundError(absl::StrFormat(
        "%s: the manifest lists no states for this room", prefix));
  }
  const RoomStateDefinition* definition = room->FindState(state_name);
  if (definition == nullptr) {
    std::vector<std::string> names;
    for (const auto& state : room->states) {
      names.push_back(state.name);
    }
    return absl::NotFoundError(
        absl::StrFormat("%s: no such state; the room has: %s", prefix,
                        absl::StrJoin(names, ", ")));
  }

  ResolvedRoomState resolved;
  resolved.room_id = room_id;
  resolved.definition = *definition;

  if (!definition->objects.native) {
    if (definition->objects.composite_asm) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "%s: %s", prefix, definition->objects.unsupported_reason));
    }
    const auto path = root / std::filesystem::path(definition->objects.file);
    auto bytes = ReadSmallFile(path, kMaxStateFileBytes);
    if (!bytes.ok()) {
      if (definition->objects.build_generated) {
        const std::string producer =
            definition->objects.build_producer.empty()
                ? BuildGeneratedRoomStateProducer(definition->objects.file)
                : definition->objects.build_producer;
        return absl::Status(
            bytes.status().code(),
            absl::StrFormat(
                "%s: object stream is build_generated (read-only) and absent "
                "on disk (%s); generate it with %s",
                prefix, bytes.status().message(), producer));
      }
      return absl::Status(bytes.status().code(),
                          absl::StrFormat("%s: object stream: %s", prefix,
                                          bytes.status().message()));
    }
    if (bytes->empty()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s: object stream %s is empty (0 bytes)", prefix, path.string()));
    }
    if (auto doors = DungeonObjectDoorListOffset(*bytes); !doors.ok()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s: object stream %s cannot be decoded: %s", prefix,
                          path.string(), doors.status().message()));
    }
    resolved.object_stream = std::move(*bytes);
  }

  if (resolve_collision && !definition->collision.native) {
    if (definition->collision.composite_asm) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "%s: %s", prefix, definition->collision.unsupported_reason));
    }
    const auto path = root / std::filesystem::path(definition->collision.file);
    auto bytes = ReadSmallFile(path, kMaxStateFileBytes);
    if (!bytes.ok()) {
      if (definition->collision.build_generated) {
        const std::string producer =
            definition->collision.build_producer.empty()
                ? BuildGeneratedRoomStateProducer(definition->collision.file)
                : definition->collision.build_producer;
        return absl::Status(
            bytes.status().code(),
            absl::StrFormat(
                "%s: collision is build_generated (read-only) and absent on "
                "disk (%s); generate it with %s",
                prefix, bytes.status().message(), producer));
      }
      return absl::Status(bytes.status().code(),
                          absl::StrFormat("%s: collision: %s", prefix,
                                          bytes.status().message()));
    }
    auto runs = DecodeRoomStateCollisionRuns(*bytes);
    if (!runs.ok()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s: collision %s cannot be decoded: %s", prefix,
                          path.string(), runs.status().message()));
    }
    resolved.collision_runs = std::move(*runs);
  }
  return resolved;
}

}  // namespace

absl::StatusOr<ResolvedRoomState> ResolveRoomState(
    const RoomStateManifest& manifest, int room_id, std::string_view state_name,
    const std::filesystem::path& root) {
  return ResolveRoomStateImpl(manifest, room_id, state_name, root,
                              /*resolve_collision=*/true);
}

absl::StatusOr<ResolvedRoomState> ResolveRoomStateObjects(
    const RoomStateManifest& manifest, int room_id, std::string_view state_name,
    const std::filesystem::path& root) {
  return ResolveRoomStateImpl(manifest, room_id, state_name, root,
                              /*resolve_collision=*/false);
}

absl::StatusOr<bool> RoomStateObjectsMatchSaved(
    const Rom& rom, const ResolvedRoomState& state) {
  if (!state.has_object_stream()) {
    return true;
  }
  auto saved = ReadDungeonObjectStream(rom, state.room_id);
  if (!saved.ok()) {
    return absl::Status(
        saved.status().code(),
        absl::StrFormat("%s: saved object stream: %s",
                        StatePrefix(state.room_id, state.definition.name),
                        saved.status().message()));
  }
  return saved->encoded_stream == state.object_stream;
}

Room LoadRoomForState(Rom* rom, const ResolvedRoomState& state,
                      const ExpandedEntityCatalog* catalog,
                      bool expanded_object_records) {
  if (!state.has_object_stream()) {
    return LoadRoomFromRom(rom, state.room_id, catalog,
                           expanded_object_records);
  }
  return LoadRoomFromRomWithObjectStream(rom, state.room_id,
                                         state.object_stream, catalog,
                                         expanded_object_records);
}

RoomStateCollision ComputeRoomStateCollision(
    const Rom& rom, const Room& room,
    const std::vector<RoomStateCollisionRun>& runs) {
  RoomStateCollision result;
  result.maps = ComputeRoomCollisionMaps(rom, MakeRoomCollisionInput(room));

  // Custom collision writes COLMAPA only.
  const CustomCollisionMap& custom = room.custom_collision();
  if (custom.has_data) {
    for (size_t cell = 0; cell < static_cast<size_t>(kCollisionMapTiles);
         ++cell) {
      if (custom.HasOverride(cell)) {
        result.maps.attributes[cell] = custom.tiles[cell];
        result.maps.sources[cell] = CollisionSource::kTilemap;
      }
    }
  }

  for (const auto& run : runs) {
    for (size_t cell = run.offset;
         cell < static_cast<size_t>(run.offset) + run.count &&
         cell < static_cast<size_t>(kRoomCollisionBytes);
         ++cell) {
      result.maps.attributes[cell] = run.value;
      result.maps.sources[cell] = CollisionSource::kTilemap;
      result.state_written.set(cell);
    }
  }
  return result;
}

const char* WaterCellClassName(WaterCellClass cell_class) {
  switch (cell_class) {
    case WaterCellClass::kDry:
      return "dry";
    case WaterCellClass::kShallow:
      return "shallow";
    case WaterCellClass::kDeep:
      return "deep";
    case WaterCellClass::kDive:
      return "dive";
    case WaterCellClass::kUnknownWater:
      return "unknown";
  }
  return "unknown";
}

WaterCellClassRgba WaterCellClassTint(WaterCellClass cell_class) {
  switch (cell_class) {
    case WaterCellClass::kShallow:
      return {90, 210, 255, 130};  // light blue
    case WaterCellClass::kDeep:
      return {30, 80, 235, 150};  // blue
    case WaterCellClass::kDive:
      return {170, 60, 230, 160};  // violet
    case WaterCellClass::kUnknownWater:
      return {255, 170, 0, 170};  // amber: not classified, never guessed
    case WaterCellClass::kDry:
      break;
  }
  return {0, 0, 0, 0};
}

WaterCellClass ClassifyWaterCell(uint8_t upper, uint8_t lower,
                                 bool water_sourced) {
  constexpr uint8_t kDeepWater = 0x08;
  constexpr uint8_t kShallowWater = 0x09;
  constexpr uint8_t kContextWater = 0x0A;
  constexpr uint8_t kWaterFillMarker = 0xF5;

  if (lower == kDeepWater && upper == 0x00) {
    return WaterCellClass::kDive;
  }
  if (upper == kDeepWater || lower == kDeepWater) {
    return WaterCellClass::kDeep;
  }
  if (upper == kShallowWater || lower == kShallowWater) {
    return WaterCellClass::kShallow;
  }
  if (upper == kContextWater || lower == kContextWater ||
      upper == kWaterFillMarker || lower == kWaterFillMarker) {
    return WaterCellClass::kUnknownWater;
  }
  if (water_sourced && (upper != 0x00 || lower != 0x00)) {
    return WaterCellClass::kUnknownWater;
  }
  return WaterCellClass::kDry;
}

RoomWaterClassMap ClassifyRoomWater(const RoomCollisionMaps& maps) {
  RoomWaterClassMap result;
  for (size_t cell = 0; cell < static_cast<size_t>(kCollisionMapTiles);
       ++cell) {
    const size_t lower_cell = cell + kCollisionMapTiles;
    const bool water_sourced =
        maps.sources[cell] == CollisionSource::kWater ||
        maps.sources[lower_cell] == CollisionSource::kWater;
    const WaterCellClass cell_class = ClassifyWaterCell(
        maps.attributes[cell], maps.attributes[lower_cell], water_sourced);
    result.cells[cell] = cell_class;
    ++result.counts[static_cast<size_t>(cell_class)];
  }
  return result;
}

namespace {

std::string StripAsmComment(std::string_view line) {
  bool in_quotes = false;
  for (size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '"') {
      in_quotes = !in_quotes;
    } else if (line[i] == ';' && !in_quotes) {
      return std::string(line.substr(0, i));
    }
  }
  return std::string(line);
}

bool IsAsmIdentChar(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool ParseAsmHexOrDec(std::string_view token, uint32_t* out) {
  token = absl::StripAsciiWhitespace(token);
  if (token.empty()) {
    return false;
  }
  int base = 10;
  if (token.front() == '$') {
    base = 16;
    token.remove_prefix(1);
  } else if (token.size() > 2 && token[0] == '0' &&
             (token[1] == 'x' || token[1] == 'X')) {
    base = 16;
    token.remove_prefix(2);
  }
  if (token.empty()) {
    return false;
  }
  uint64_t val = 0;
  for (char c : token) {
    const int digit =
        (c >= '0' && c <= '9')
            ? (c - '0')
            : ((c >= 'a' && c <= 'f')
                   ? (c - 'a' + 10)
                   : ((c >= 'A' && c <= 'F') ? (c - 'A' + 10) : -1));
    if (digit < 0 || digit >= base) {
      return false;
    }
    val = (val * static_cast<uint64_t>(base)) + static_cast<uint64_t>(digit);
    if (val > 0xFFFFFFFFULL) {
      return false;
    }
  }
  *out = static_cast<uint32_t>(val);
  return true;
}

bool IsImplied65816Opcode(std::string_view word) {
  static constexpr const char* kImplied[] = {
      "RTL", "RTS", "RTI", "NOP", "CLC", "SEC", "CLD", "SED", "CLI",
      "SEI", "CLV", "PHA", "PLA", "PHB", "PLB", "PHP", "PLP", "PHX",
      "PLX", "PHY", "PLY", "PHD", "PLD", "PHK", "TAX", "TXA", "TAY",
      "TYA", "TSX", "TXS", "TCD", "TDC", "TCS", "TSC", "TXY", "TYX",
      "INX", "DEX", "INY", "DEY", "INA", "DEA", "INC", "DEC", "ASL",
      "LSR", "ROL", "ROR", "XBA", "XCE", "WAI", "STP", "BRK"};
  for (const char* op : kImplied) {
    if (absl::EqualsIgnoreCase(word, op)) {
      return true;
    }
  }
  return false;
}

bool IsIncbinSliceColon(std::string_view part) {
  part = absl::StripAsciiWhitespace(part);
  if (part.size() < 8 || part.back() != '"') {
    return false;
  }
  if (!absl::StartsWithIgnoreCase(part, "incbin")) {
    return false;
  }
  return std::isspace(static_cast<unsigned char>(part[6])) != 0 ||
         part[6] == '"';
}

struct AsmStmt {
  std::string label;  // non-empty if this statement is a label declaration
  std::string text;   // non-empty if instruction/directive
};

std::vector<AsmStmt> TokenizeAsmStatements(std::string_view source) {
  std::vector<AsmStmt> out;
  bool inside_macro = false;
  size_t pos = 0;
  while (pos < source.size()) {
    const size_t eol = source.find('\n', pos);
    const std::string_view raw_line = eol == std::string_view::npos
                                          ? source.substr(pos)
                                          : source.substr(pos, eol - pos);
    pos = (eol == std::string_view::npos) ? source.size() : (eol + 1);

    std::string line = StripAsmComment(raw_line);
    std::string_view sv = absl::StripAsciiWhitespace(line);
    if (sv.empty() || sv.front() == '!') {
      continue;
    }
    if (absl::StartsWithIgnoreCase(sv, "macro") &&
        (sv.size() == 5 ||
         std::isspace(static_cast<unsigned char>(sv[5])) != 0)) {
      inside_macro = true;
      continue;
    }
    if (absl::EqualsIgnoreCase(sv, "endmacro")) {
      inside_macro = false;
      continue;
    }
    if (inside_macro) {
      continue;
    }
    // Split on top-level ':' outside quotes, keeping Asar incbin slice suffixes
    // (`incbin "path.bin":start..end`) attached to the incbin directive.
    size_t start = 0;
    bool in_quotes = false;
    for (size_t i = 0; i <= sv.size(); ++i) {
      const bool at_end = (i == sv.size());
      if (!at_end && sv[i] == '"') {
        in_quotes = !in_quotes;
        continue;
      }
      if (!at_end && !in_quotes && sv[i] == ':' &&
          IsIncbinSliceColon(sv.substr(start, i - start))) {
        continue;
      }
      if (at_end || (!in_quotes && sv[i] == ':')) {
        std::string_view part =
            absl::StripAsciiWhitespace(sv.substr(start, i - start));
        if (!part.empty() && part != "{" && part != "}") {
          const bool has_ws =
              std::any_of(part.begin(), part.end(),
                          [](unsigned char c) { return std::isspace(c) != 0; });
          const bool has_colon = (!at_end && sv[i] == ':');
          const bool colonless_sublabel =
              !has_ws && part.size() > 1 && part.front() == '.' &&
              std::all_of(part.begin() + 1, part.end(), IsAsmIdentChar);
          if (!has_ws && (has_colon || colonless_sublabel) &&
              !IsImplied65816Opcode(part)) {
            out.push_back({std::string(part), ""});
          } else {
            out.push_back({"", std::string(part)});
          }
        }
        start = i + 1;
      }
    }
  }
  return out;
}

uint32_t ParseWaterGateAddressFromSram(const std::filesystem::path& root) {
  constexpr uint32_t kDefaultAddr = 0x7EF411;
  if (root.empty()) {
    return kDefaultAddr;
  }
  const auto bytes =
      ReadSmallFile(root / kDefaultSramAsmPath, kMaxManifestBytes);
  if (!bytes.ok()) {
    return kDefaultAddr;
  }
  std::string_view text(reinterpret_cast<const char*>(bytes->data()),
                        bytes->size());
  size_t pos = 0;
  while (pos < text.size()) {
    const size_t eol = text.find('\n', pos);
    std::string line = StripAsmComment(eol == std::string_view::npos
                                           ? text.substr(pos)
                                           : text.substr(pos, eol - pos));
    pos = (eol == std::string_view::npos) ? text.size() : (eol + 1);
    const size_t eq = line.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string_view lhs =
        absl::StripAsciiWhitespace(std::string_view(line).substr(0, eq));
    if (lhs == "WaterGateStates") {
      uint32_t addr = 0;
      if (ParseAsmHexOrDec(std::string_view(line).substr(eq + 1), &addr) &&
          addr != 0) {
        return addr;
      }
    }
  }
  return kDefaultAddr;
}

struct AsmBranchOutcome {
  int room_id = -1;
  RoomStateCondition condition;
  std::string macro_name;
  RoomStateSource source;
};

bool ParseBranchInst(std::string_view stmt, std::string* mnemonic,
                     std::string* operand) {
  stmt = absl::StripAsciiWhitespace(stmt);
  size_t sp = 0;
  while (sp < stmt.size() &&
         std::isspace(static_cast<unsigned char>(stmt[sp])) == 0) {
    ++sp;
  }
  if (sp == 0) {
    return false;
  }
  std::string_view raw_op = stmt.substr(0, sp);
  const size_t dot = raw_op.find('.');
  if (dot != std::string_view::npos) {
    raw_op = raw_op.substr(0, dot);
  }
  *mnemonic = absl::AsciiStrToUpper(raw_op);
  *operand = std::string(absl::StripAsciiWhitespace(stmt.substr(sp)));
  return true;
}

bool IsInlineDataDirective(std::string_view op) {
  return op == "DB" || op == "DW" || op == "DL" || op == "DD" ||
         op == "FILLBYTE" || op == "FILL" || op == "PADBYTE" || op == "PAD";
}

bool IsSectionResetDirective(std::string_view op) {
  return op == "ORG" || op == "PUSHPC" || op == "PULLPC" || op == "FREEDATA" ||
         op == "FREECODE" || op == "NAMESPACE";
}

struct AsmDataLabelInfo {
  int incbin_count = 0;
  bool has_incbin_slice = false;
  bool has_inline_data = false;
  std::string file;
  std::vector<std::string> referenced_files;
};

struct ParsedD4AsmData {
  std::map<std::string, AsmDataLabelInfo> data_labels;
  std::optional<size_t> select_start;
  size_t select_end = 0;
  std::optional<size_t> collision_start;
  size_t collision_end = 0;
};

bool IsCompositeDataLabel(const AsmDataLabelInfo& info) {
  return info.has_incbin_slice || info.incbin_count > 1 || info.has_inline_data;
}

std::string FormatCompositeAsmReason(std::string_view label,
                                     const AsmDataLabelInfo& info,
                                     std::string_view asm_source_display) {
  std::vector<std::string> reasons;
  if (info.has_incbin_slice) {
    reasons.push_back("incbin slices");
  }
  if (info.incbin_count > 1) {
    reasons.push_back("multiple incbins");
  }
  if (info.has_inline_data) {
    reasons.push_back("inline db/dw data");
  }
  return absl::StrFormat(
      "ASM label '%s' uses %s rather than a single whole binary; edit %s "
      "directly instead of writing a raw .bin",
      label, absl::StrJoin(reasons, ", "), asm_source_display);
}

ParsedD4AsmData ParseD4DataLabels(const std::vector<AsmStmt>& stmts) {
  ParsedD4AsmData parsed;
  parsed.select_end = stmts.size();
  parsed.collision_end = stmts.size();
  std::string current_top_label;

  for (size_t i = 0; i < stmts.size(); ++i) {
    if (!stmts[i].label.empty()) {
      if (stmts[i].label[0] != '.') {
        if (parsed.select_start.has_value() &&
            parsed.select_end == stmts.size()) {
          parsed.select_end = i;
        }
        if (parsed.collision_start.has_value() &&
            parsed.collision_end == stmts.size()) {
          parsed.collision_end = i;
        }
        current_top_label = stmts[i].label;
        if (current_top_label == "D4Water_SelectObjects") {
          parsed.select_start = i + 1;
          parsed.select_end = stmts.size();
        } else if (current_top_label == "D4Water_ApplyCollision") {
          parsed.collision_start = i + 1;
          parsed.collision_end = stmts.size();
        }
      }
      continue;
    }
    if (!current_top_label.empty()) {
      std::string op;
      std::string arg;
      if (!ParseBranchInst(stmts[i].text, &op, &arg)) {
        continue;
      }
      if (IsSectionResetDirective(op)) {
        current_top_label.clear();
        continue;
      }
      if (op == "INCBIN") {
        const size_t q1 = arg.find('"');
        const size_t q2 = (q1 == std::string::npos) ? std::string::npos
                                                    : arg.find('"', q1 + 1);
        if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1 + 1) {
          auto& info = parsed.data_labels[current_top_label];
          ++info.incbin_count;
          const std::string raw_path = arg.substr(q1 + 1, q2 - q1 - 1);
          if (std::find(info.referenced_files.begin(),
                        info.referenced_files.end(),
                        raw_path) == info.referenced_files.end()) {
            info.referenced_files.push_back(raw_path);
          }
          const std::string_view trailing =
              absl::StripAsciiWhitespace(std::string_view(arg).substr(q2 + 1));
          if (!trailing.empty()) {
            info.has_incbin_slice = true;
          }
          if (info.incbin_count == 1 && !info.has_incbin_slice) {
            info.file = raw_path;
          }
        }
      } else if (IsInlineDataDirective(op)) {
        parsed.data_labels[current_top_label].has_inline_data = true;
      }
    }
  }
  return parsed;
}

std::filesystem::path ResolveD4AsmPath(const std::filesystem::path& root,
                                       const std::filesystem::path& asm_path) {
  std::filesystem::path resolved_asm = asm_path;
  if (resolved_asm.empty()) {
    resolved_asm = root / kDefaultD4WaterControlAsmPath;
  } else if (resolved_asm.is_relative() && !root.empty()) {
    std::error_code ec;
    if (!std::filesystem::exists(resolved_asm, ec)) {
      resolved_asm = root / resolved_asm;
    }
  }
  return resolved_asm;
}

bool PathsReferToSameFile(const std::filesystem::path& a,
                          const std::filesystem::path& b) {
  if (a.empty() || b.empty()) {
    return false;
  }
  std::error_code ec;
  if (std::filesystem::exists(a, ec) && !ec && std::filesystem::exists(b, ec) &&
      !ec) {
    const bool eq = std::filesystem::equivalent(a, b, ec);
    if (!ec) {
      return eq;
    }
  }
  ec.clear();
  const auto norm_a = std::filesystem::weakly_canonical(a, ec);
  const auto path_a = ec ? a.lexically_normal() : norm_a;
  ec.clear();
  const auto norm_b = std::filesystem::weakly_canonical(b, ec);
  const auto path_b = ec ? b.lexically_normal() : norm_b;
  return path_a == path_b;
}

void TraceD4Routine(const std::vector<AsmStmt>& stmts, size_t routine_start,
                    size_t routine_end,
                    const std::map<std::string, uint8_t>& macros,
                    uint32_t water_gate_addr,
                    const std::map<std::string, RoomStateSource>& asm_sources,
                    std::vector<AsmBranchOutcome>* outcomes) {
  std::map<std::string, size_t> local_labels;
  for (size_t i = routine_start; i < routine_end; ++i) {
    if (!stmts[i].label.empty() && stmts[i].label[0] == '.') {
      local_labels[stmts[i].label] = i;
    }
  }
  struct ExecState {
    size_t pc = 0;
    int room_id = -1;
    bool loaded_room = false;
    int pending_cmp_room = -1;
    bool loaded_water = false;
    uint8_t pending_mask = 0;
    std::string pending_macro;
    std::optional<RoomStateCondition> cond;
    bool resolved = false;
  };
  auto record_source = [&](const ExecState& s, RoomStateSource src) {
    if (s.room_id >= 0 && s.cond.has_value()) {
      outcomes->push_back(
          {s.room_id, *s.cond, s.pending_macro, std::move(src)});
    }
  };
  std::vector<ExecState> worklist;
  ExecState init;
  init.pc = routine_start;
  worklist.push_back(init);
  size_t steps = 0;
  constexpr size_t kMaxTraceSteps = 2048;
  using VisitedKey = std::tuple<size_t, int, bool, int, bool, uint8_t, bool,
                                uint32_t, uint8_t, bool, bool>;
  std::set<VisitedKey> visited;
  while (!worklist.empty() && steps++ < kMaxTraceSteps) {
    ExecState cur = worklist.back();
    worklist.pop_back();
    while (cur.pc < routine_end && steps++ < kMaxTraceSteps) {
      const VisitedKey vkey(
          cur.pc, cur.room_id, cur.loaded_room, cur.pending_cmp_room,
          cur.loaded_water, cur.pending_mask, cur.cond.has_value(),
          cur.cond.has_value() ? cur.cond->address : 0,
          cur.cond.has_value() ? cur.cond->mask : 0,
          cur.cond.has_value() ? cur.cond->set : false, cur.resolved);
      if (!visited.insert(vkey).second) {
        break;
      }
      const AsmStmt& st = stmts[cur.pc];
      if (!st.label.empty()) {
        // Allow `.room37` fallback labeling in ApplyCollision if reached directly.
        if (cur.room_id < 0 && absl::StartsWithIgnoreCase(st.label, ".room") &&
            st.label.size() >= 7) {
          uint32_t parsed = 0;
          if (ParseAsmHexOrDec(std::string("$") + st.label.substr(5),
                               &parsed) &&
              parsed < static_cast<uint32_t>(kNumberOfRooms)) {
            cur.room_id = static_cast<int>(parsed);
          }
        }
        ++cur.pc;
        continue;
      }
      std::string op;
      std::string arg;
      if (!ParseBranchInst(st.text, &op, &arg)) {
        ++cur.pc;
        continue;
      }
      if (op == "LDA") {
        if (absl::EqualsIgnoreCase(arg, "$7E00A0") ||
            absl::EqualsIgnoreCase(arg, "$00A0") ||
            absl::EqualsIgnoreCase(arg, "$A0")) {
          cur.loaded_room = true;
          cur.pending_cmp_room = -1;
          cur.loaded_water = false;
        } else if (absl::EqualsIgnoreCase(arg, "WaterGateStates") ||
                   absl::EqualsIgnoreCase(
                       arg, absl::StrFormat("$%06X", water_gate_addr))) {
          cur.loaded_water = true;
          cur.pending_mask = 0;
          cur.loaded_room = false;
        } else if (!cur.resolved && cur.room_id >= 0 && cur.cond.has_value()) {
          // Scan operand tokens for any known data label.
          for (size_t i = 0; i < arg.size();) {
            if (std::isalpha(static_cast<unsigned char>(arg[i])) ||
                arg[i] == '_') {
              size_t j = i;
              while (j < arg.size() && IsAsmIdentChar(arg[j])) {
                ++j;
              }
              const std::string ident = arg.substr(i, j - i);
              if (const auto it = asm_sources.find(ident);
                  it != asm_sources.end()) {
                record_source(cur, it->second);
                cur.resolved = true;
                break;
              }
              i = j;
            } else {
              ++i;
            }
          }
        }
      } else if (op == "CMP" && cur.loaded_room) {
        std::string_view imm = arg;
        if (!imm.empty() && imm.front() == '#') {
          imm.remove_prefix(1);
        }
        uint32_t room_val = 0;
        if (ParseAsmHexOrDec(imm, &room_val) &&
            room_val < static_cast<uint32_t>(kNumberOfRooms)) {
          cur.pending_cmp_room = static_cast<int>(room_val);
        }
      } else if (op == "AND" && cur.loaded_water) {
        std::string_view imm = arg;
        if (!imm.empty() && imm.front() == '#') {
          imm.remove_prefix(1);
        }
        imm = absl::StripAsciiWhitespace(imm);
        if (!imm.empty() && imm.front() == '!') {
          const auto it = macros.find(std::string(imm.substr(1)));
          if (it != macros.end()) {
            cur.pending_mask = it->second;
            cur.pending_macro = std::string(imm.substr(1));
          }
        } else {
          uint32_t mask_val = 0;
          if (ParseAsmHexOrDec(imm, &mask_val) && mask_val <= 0xFF) {
            cur.pending_mask = static_cast<uint8_t>(mask_val);
            cur.pending_macro.clear();
          }
        }
      } else if (op == "BEQ" || op == "BNE") {
        const auto target_it = local_labels.find(arg);
        if (target_it != local_labels.end() && target_it->second > cur.pc) {
          if (cur.loaded_room && cur.pending_cmp_room >= 0) {
            ExecState taken = cur;
            taken.pc = target_it->second;
            taken.pending_cmp_room = -1;
            if (op == "BEQ") {
              taken.room_id = cur.pending_cmp_room;
              worklist.push_back(taken);
              cur.pending_cmp_room = -1;
            } else {
              worklist.push_back(taken);
              cur.room_id = cur.pending_cmp_room;
              cur.pending_cmp_room = -1;
            }
          } else if (cur.loaded_water && cur.pending_mask != 0 &&
                     cur.room_id >= 0) {
            const bool taken_set = (op == "BNE");
            ExecState taken = cur;
            taken.pc = target_it->second;
            taken.cond = RoomStateCondition{water_gate_addr, cur.pending_mask,
                                            taken_set, "WaterGateStates"};
            worklist.push_back(taken);

            cur.cond = RoomStateCondition{water_gate_addr, cur.pending_mask,
                                          !taken_set, "WaterGateStates"};
          } else {
            ExecState taken = cur;
            taken.pc = target_it->second;
            worklist.push_back(taken);
          }
        }
      } else if (op == "BRA" || op == "JMP") {
        const auto target_it = local_labels.find(arg);
        if ((absl::EqualsIgnoreCase(arg, ".original") ||
             absl::EqualsIgnoreCase(arg, ".done")) &&
            !cur.resolved) {
          RoomStateSource src;
          src.native = true;
          record_source(cur, std::move(src));
          cur.resolved = true;
          break;
        }
        if (target_it != local_labels.end() && target_it->second != cur.pc) {
          cur.pc = target_it->second;
          continue;
        }
        break;
      } else if (op == "RTL" || op == "RTS") {
        if (!cur.resolved) {
          RoomStateSource src;
          src.native = true;
          record_source(cur, std::move(src));
          cur.resolved = true;
        }
        break;
      }
      ++cur.pc;
    }
  }
}

void AssignStateNameAndLabel(const AsmBranchOutcome& outcome, std::string* name,
                             std::string* label) {
  const bool set = outcome.condition.set;
  const std::string lower_macro = absl::AsciiStrToLower(outcome.macro_name);
  if (absl::StrContains(lower_macro, "high") ||
      outcome.condition.mask == 0x04) {
    *name = set ? "high" : "low";
    *label = set ? "High water" : "Low water";
    return;
  }
  if (absl::StrContains(lower_macro, "inlet") ||
      outcome.condition.mask == 0x10) {
    *name = set ? "open" : "closed";
    *label = set ? "Inlet open" : "Inlet closed";
    return;
  }
  *name = absl::StrFormat("bit%02x_%s", outcome.condition.mask,
                          set ? "set" : "clear");
  *label = absl::StrFormat("Bit $%02X %s", outcome.condition.mask,
                           set ? "set" : "clear");
}

void AppendNote(std::string* existing, std::string_view addition) {
  if (addition.empty()) {
    return;
  }
  if (!existing->empty()) {
    if (absl::StrContains(*existing, addition)) {
      return;
    }
    existing->append("; ");
  }
  existing->append(addition);
}

}  // namespace

absl::StatusOr<std::optional<CompositeAsmBinReference>>
FindCompositeAsmReferenceForBin(const std::filesystem::path& root,
                                const std::filesystem::path& target_bin_path,
                                const std::filesystem::path& asm_path) {
  const std::filesystem::path resolved_asm = ResolveD4AsmPath(root, asm_path);
  std::error_code ec;
  if (!std::filesystem::is_regular_file(resolved_asm, ec)) {
    return std::nullopt;
  }
  auto bytes = ReadSmallFile(resolved_asm, kMaxManifestBytes);
  if (!bytes.ok()) {
    return absl::Status(
        bytes.status().code(),
        absl::StrFormat("d4_water_control.asm: %s", bytes.status().message()));
  }
  const std::string_view text(reinterpret_cast<const char*>(bytes->data()),
                              bytes->size());
  std::error_code rel_ec;
  const std::filesystem::path rel_asm =
      root.empty() ? resolved_asm
                   : std::filesystem::relative(resolved_asm, root, rel_ec);
  const std::string asm_source_display =
      (!rel_ec && !rel_asm.empty()) ? rel_asm.string() : resolved_asm.string();

  const std::vector<AsmStmt> stmts = TokenizeAsmStatements(text);
  const ParsedD4AsmData parsed = ParseD4DataLabels(stmts);
  const std::filesystem::path target_full =
      (target_bin_path.is_absolute() || root.empty())
          ? target_bin_path
          : (root / target_bin_path);

  for (const auto& [label, info] : parsed.data_labels) {
    if (!IsCompositeDataLabel(info)) {
      continue;
    }
    for (const std::string& ref_file : info.referenced_files) {
      const std::filesystem::path ref_path(ref_file);
      const std::filesystem::path ref_full =
          (ref_path.is_absolute() || root.empty()) ? ref_path
                                                   : (root / ref_path);
      if (PathsReferToSameFile(target_full, ref_full)) {
        CompositeAsmBinReference match;
        match.asm_path = asm_source_display;
        match.asm_label = label;
        match.bin_path = ref_file;
        match.reason =
            FormatCompositeAsmReason(label, info, asm_source_display);
        return match;
      }
    }
  }
  return std::nullopt;
}

absl::StatusOr<RoomStateManifest> DiscoverRoomStatesFromD4WaterAsm(
    const std::filesystem::path& root, const std::filesystem::path& asm_path) {
  const std::filesystem::path resolved_asm = ResolveD4AsmPath(root, asm_path);
  auto bytes = ReadSmallFile(resolved_asm, kMaxManifestBytes);
  if (!bytes.ok()) {
    return absl::Status(
        bytes.status().code(),
        absl::StrFormat("d4_water_control.asm: %s", bytes.status().message()));
  }
  const std::string_view text(reinterpret_cast<const char*>(bytes->data()),
                              bytes->size());

  std::error_code rel_ec;
  std::filesystem::path rel_asm =
      root.empty() ? resolved_asm
                   : std::filesystem::relative(resolved_asm, root, rel_ec);
  const std::string asm_source_display =
      (!rel_ec && !rel_asm.empty()) ? rel_asm.string() : resolved_asm.string();

  // Extract !Macro = $XX definitions.
  std::map<std::string, uint8_t> macros;
  {
    size_t pos = 0;
    while (pos < text.size()) {
      const size_t eol = text.find('\n', pos);
      std::string line = StripAsmComment(eol == std::string_view::npos
                                             ? text.substr(pos)
                                             : text.substr(pos, eol - pos));
      pos = (eol == std::string_view::npos) ? text.size() : (eol + 1);
      std::string_view sv = absl::StripAsciiWhitespace(line);
      if (!sv.empty() && sv.front() == '!') {
        const size_t eq = sv.find('=');
        if (eq != std::string_view::npos) {
          std::string_view name =
              absl::StripAsciiWhitespace(sv.substr(1, eq - 1));
          uint32_t val = 0;
          if (!name.empty() && ParseAsmHexOrDec(sv.substr(eq + 1), &val) &&
              val <= 0xFF) {
            macros[std::string(name)] = static_cast<uint8_t>(val);
          }
        }
      }
    }
  }

  const std::vector<AsmStmt> stmts = TokenizeAsmStatements(text);
  const ParsedD4AsmData parsed = ParseD4DataLabels(stmts);

  if (!parsed.select_start.has_value()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s: missing D4Water_SelectObjects dispatch routine",
                        resolved_asm.string()));
  }

  std::map<std::string, RoomStateSource> asm_sources;
  std::map<std::string, std::string> label_notes;
  for (const auto& [label, info] : parsed.data_labels) {
    if (info.incbin_count == 0 && !info.has_inline_data) {
      continue;
    }
    RoomStateSource src;
    src.native = false;
    src.asm_label = label;
    src.referenced_files = info.referenced_files;
    if (info.incbin_count == 1 && !info.has_incbin_slice &&
        !info.has_inline_data && !info.file.empty()) {
      src.file = info.file;
      if (IsBuildGeneratedRoomStatePath(src.file)) {
        src.build_generated = true;
        src.build_producer = BuildGeneratedRoomStateProducer(src.file);
        label_notes[label] = absl::StrFormat(
            "build_generated (read-only): %s is generated by %s", src.file,
            src.build_producer);
      }
    } else {
      src.composite_asm = true;
      src.unsupported_reason =
          FormatCompositeAsmReason(label, info, asm_source_display);
      label_notes[label] = src.unsupported_reason;
    }
    asm_sources.emplace(label, std::move(src));
  }

  const uint32_t water_gate_addr = ParseWaterGateAddressFromSram(root);
  std::vector<AsmBranchOutcome> object_outcomes;
  TraceD4Routine(stmts, *parsed.select_start, parsed.select_end, macros,
                 water_gate_addr, asm_sources, &object_outcomes);
  std::vector<AsmBranchOutcome> collision_outcomes;
  if (parsed.collision_start.has_value()) {
    TraceD4Routine(stmts, *parsed.collision_start, parsed.collision_end, macros,
                   water_gate_addr, asm_sources, &collision_outcomes);
  }

  using StateKey = std::tuple<int, uint8_t, bool>;
  struct CombinedState {
    int room_id = 0;
    RoomStateDefinition def;
    bool has_objects = false;
  };
  std::map<StateKey, CombinedState> combined;
  for (const auto& out : object_outcomes) {
    const StateKey key(out.room_id, out.condition.mask, out.condition.set);
    auto& entry = combined[key];
    entry.room_id = out.room_id;
    AssignStateNameAndLabel(out, &entry.def.name, &entry.def.label);
    entry.def.when = {out.condition};
    entry.def.objects = out.source;
    if (!out.source.native) {
      if (const auto note_it = label_notes.find(out.source.asm_label);
          note_it != label_notes.end()) {
        AppendNote(&entry.def.note, note_it->second);
      }
    }
    entry.has_objects = true;
  }
  for (const auto& out : collision_outcomes) {
    const StateKey key(out.room_id, out.condition.mask, out.condition.set);
    auto& entry = combined[key];
    if (!entry.has_objects) {
      entry.room_id = out.room_id;
      AssignStateNameAndLabel(out, &entry.def.name, &entry.def.label);
      entry.def.when = {out.condition};
    }
    entry.def.collision = out.source;
    if (!out.source.native) {
      if (const auto note_it = label_notes.find(out.source.asm_label);
          note_it != label_notes.end()) {
        AppendNote(&entry.def.note, note_it->second);
      }
    }
  }

  if (combined.empty()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s: no room water states discovered in D4Water_SelectObjects",
        resolved_asm.string()));
  }

  RoomStateManifest manifest;
  manifest.version = kRoomStateManifestVersion;
  manifest.description =
      "Discovered dynamically from D4Water_SelectObjects and "
      "D4Water_ApplyCollision";
  manifest.source = asm_source_display;

  std::map<int, RoomStateSet> by_room;
  for (const auto& [key, entry] : combined) {
    auto& room = by_room[entry.room_id];
    room.room_id = entry.room_id;
    if (entry.room_id == 0x25) {
      room.label = "Zora Temple Dam";
    } else if (entry.room_id == 0x26) {
      room.label = "Zora Temple Reservoir";
    } else if (entry.room_id == 0x37) {
      room.label = "Zora Temple Spillway";
    }
    room.states.push_back(entry.def);
  }
  for (auto& [room_id, room_set] : by_room) {
    manifest.rooms.push_back(std::move(room_set));
  }
  return manifest;
}

}  // namespace yaze::zelda3
