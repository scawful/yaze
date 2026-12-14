#include "zelda3/dungeon/room_state_manifest.h"

#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <system_error>
#include <utility>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "rom/rom.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/room.h"

#if defined(YAZE_WITH_JSON)
#include "nlohmann/json.hpp"
#endif

namespace yaze::zelda3 {

namespace {

constexpr size_t kMaxManifestBytes = 1024 * 1024;
constexpr size_t kMaxStateFileBytes = 64 * 1024;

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

absl::StatusOr<ResolvedRoomState> ResolveRoomState(
    const RoomStateManifest& manifest, int room_id, std::string_view state_name,
    const std::filesystem::path& root) {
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
    const auto path = root / std::filesystem::path(definition->objects.file);
    auto bytes = ReadSmallFile(path, kMaxStateFileBytes);
    if (!bytes.ok()) {
      return absl::Status(bytes.status().code(),
                          absl::StrFormat("%s: object stream: %s", prefix,
                                          bytes.status().message()));
    }
    if (auto doors = DungeonObjectDoorListOffset(*bytes); !doors.ok()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s: object stream %s cannot be decoded: %s", prefix,
                          path.string(), doors.status().message()));
    }
    resolved.object_stream = std::move(*bytes);
  }

  if (!definition->collision.native) {
    const auto path = root / std::filesystem::path(definition->collision.file);
    auto bytes = ReadSmallFile(path, kMaxStateFileBytes);
    if (!bytes.ok()) {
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

}  // namespace yaze::zelda3
