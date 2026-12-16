#include "cli/handlers/game/dungeon_room_states_commands.h"

#include <string>
#include <system_error>
#include <vector>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "cli/service/resources/command_context.h"
#include "core/project.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/types/snes_palette.h"
#include "core/features.h"
#include "core/source_artifact_publisher.h"
#include "rom/snes.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/draw_routines/draw_routine_types.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/object_dimensions.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace {

namespace fs = std::filesystem;

constexpr const char* kRoomStateOptions[] = {"room-state", "room-states",
                                             "state-root"};

// The project's code folder as an absolute path; empty without a project.
fs::path ProjectCodeRoot(const project::YazeProject* project) {
  if (project == nullptr || project->code_folder.empty()) {
    return {};
  }
  return fs::path(project->GetAbsolutePath(project->code_folder));
}

std::string SourceName(const zelda3::RoomStateSource& source) {
  if (source.native) {
    return "native";
  }
  if (source.composite_asm) {
    return absl::StrFormat("composite:%s", source.asm_label);
  }
  if (source.build_generated) {
    return absl::StrFormat("build_generated:%s", source.file);
  }
  return source.file;
}

}  // namespace

absl::Status ValidateRoomStateArgs(const resources::ArgumentParser& parser) {
  for (const char* name : kRoomStateOptions) {
    const auto value = parser.GetString(name);
    if ((parser.HasFlag(name) && !value.has_value()) ||
        (value.has_value() && value->empty())) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s requires a value", name));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<RoomStateInputs> LoadRoomStateInputs(
    const resources::ArgumentParser& parser,
    const project::YazeProject* project) {
  const fs::path code_root = ProjectCodeRoot(project);
  const auto state_root_arg = parser.GetString("state-root");
  RoomStateInputs inputs;
  std::error_code ec;
  bool use_asm = false;

  if (const auto path = parser.GetString("room-states"); path.has_value()) {
    inputs.manifest_path = fs::path(*path);
    use_asm = absl::EqualsIgnoreCase(inputs.manifest_path.extension().string(),
                                     ".asm");
  } else {
    const fs::path search_root =
        state_root_arg.has_value() ? fs::path(*state_root_arg) : code_root;
    if (search_root.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "No room-state manifest: pass "
          "--room-states=<manifest.json|d4_water_control.asm>, "
          "--state-root=<dir>, or --project-context=<project.yaze> for a "
          "project that has %s or %s in its code folder",
          kDefaultRoomStateManifestPath,
          zelda3::kDefaultD4WaterControlAsmPath));
    }
    const fs::path json_path = search_root / kDefaultRoomStateManifestPath;
    const fs::path asm_path =
        search_root / zelda3::kDefaultD4WaterControlAsmPath;
    if (fs::is_regular_file(json_path, ec)) {
      inputs.manifest_path = json_path;
      use_asm = false;
    } else if (fs::is_regular_file(asm_path, ec)) {
      inputs.manifest_path = asm_path;
      use_asm = true;
    } else {
      return absl::NotFoundError(
          absl::StrFormat("Room-state manifest not found: checked %s and %s",
                          json_path.string(), asm_path.string()));
    }
  }
  if (!fs::is_regular_file(inputs.manifest_path, ec)) {
    return absl::NotFoundError(absl::StrFormat(
        "Room-state manifest not found: %s", inputs.manifest_path.string()));
  }
  if (state_root_arg.has_value()) {
    inputs.root = fs::path(*state_root_arg);
  } else if (!code_root.empty()) {
    inputs.root = code_root;
  } else {
    const fs::path parent =
        fs::absolute(inputs.manifest_path, ec).parent_path();
    if (use_asm &&
        absl::EqualsIgnoreCase(parent.filename().string(), "Dungeons") &&
        parent.has_parent_path()) {
      inputs.root = parent.parent_path();
    } else {
      inputs.root = parent;
    }
  }
  if (!fs::is_directory(inputs.root, ec)) {
    return absl::NotFoundError(absl::StrFormat(
        "Room-state root is not a folder: %s", inputs.root.string()));
  }
  if (use_asm) {
    inputs.source_kind = "asm";
    ASSIGN_OR_RETURN(inputs.manifest, zelda3::DiscoverRoomStatesFromD4WaterAsm(
                                          inputs.root, inputs.manifest_path));
  } else {
    inputs.source_kind = "json";
    ASSIGN_OR_RETURN(inputs.manifest,
                     zelda3::LoadRoomStateManifestFile(inputs.manifest_path));
  }
  return inputs;
}

void AddRoomStateDefinitionFields(resources::OutputFormatter& formatter,
                                  const zelda3::RoomStateDefinition& state) {
  formatter.AddField("name", state.name);
  if (!state.label.empty()) {
    formatter.AddField("label", state.label);
  }
  if (!state.note.empty()) {
    formatter.AddField("note", state.note);
  }
  formatter.BeginArray("when");
  for (const auto& condition : state.when) {
    formatter.BeginObject();
    formatter.AddField("address", absl::StrFormat("0x%06X", condition.address));
    formatter.AddField("mask", absl::StrFormat("0x%02X", condition.mask));
    formatter.AddField("set", condition.set);
    if (!condition.symbol.empty()) {
      formatter.AddField("symbol", condition.symbol);
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.AddField("objects", SourceName(state.objects));
  formatter.AddField("collision", SourceName(state.collision));
  if (state.objects.build_generated || state.collision.build_generated) {
    formatter.AddField("build_generated", true);
    formatter.AddField("read_only", true);
    const std::string& producer = !state.objects.build_producer.empty()
                                      ? state.objects.build_producer
                                      : state.collision.build_producer;
    if (!producer.empty()) {
      formatter.AddField("build_producer", producer);
    }
  }
}

absl::Status DungeonRoomStatesCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"room"}));
  return ValidateRoomStateArgs(parser);
}

absl::Status DungeonRoomStatesCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  ASSIGN_OR_RETURN(const int room_id, parser.GetInt("room"));
  if (room_id < 0 || room_id >= zelda3::kNumberOfRooms) {
    return absl::OutOfRangeError(
        absl::StrFormat("Room ID 0x%02X is out of range", room_id));
  }
  const bool has_rom = (rom != nullptr && rom->is_loaded());
  ASSIGN_OR_RETURN(const auto inputs, LoadRoomStateInputs(parser, project_));

  formatter.AddField("room_id", absl::StrFormat("0x%02X", room_id));
  formatter.AddField("manifest", inputs.manifest_path.string());
  formatter.AddField("state_root", inputs.root.string());
  formatter.AddField("manifest_version", inputs.manifest.version);
  formatter.AddField("source_kind", inputs.source_kind);
  formatter.AddField("rom_loaded", has_rom);

  const zelda3::RoomStateSet* room = inputs.manifest.FindRoom(room_id);
  if (room != nullptr && !room->label.empty()) {
    formatter.AddField("label", room->label);
  }
  formatter.AddField("state_count",
                     room ? static_cast<int>(room->states.size()) : 0);

  // Decode every state before reporting, so one bad state cannot hide behind
  // a good one. The exit status covers the whole room.
  std::vector<std::string> failures;
  formatter.BeginArray("states");
  if (room != nullptr) {
    for (const auto& definition : room->states) {
      formatter.BeginObject();
      AddRoomStateDefinitionFields(formatter, definition);
      auto resolved = zelda3::ResolveRoomState(inputs.manifest, room_id,
                                               definition.name, inputs.root);
      absl::Status status = resolved.status();
      if (has_rom && status.ok()) {
        auto matches = zelda3::RoomStateObjectsMatchSaved(*rom, *resolved);
        if (matches.ok()) {
          formatter.AddField("objects_match_saved", *matches);
        } else {
          status = absl::Status(
              matches.status().code(),
              absl::StrFormat("room 0x%02X state '%s': saved object stream "
                              "cannot be read: %s",
                              room_id, definition.name,
                              matches.status().message()));
        }
      }
      formatter.AddField("decodes", status.ok());
      if (status.ok()) {
        formatter.AddField("object_stream_bytes",
                           static_cast<int>(resolved->object_stream.size()));
        formatter.AddField(
            "collision_cells",
            zelda3::RoomStateCollisionCellCount(resolved->collision_runs));
      } else {
        formatter.AddField("error", std::string(status.message()));
        failures.emplace_back(status.message());
      }
      formatter.EndObject();
    }
  }
  formatter.EndArray();

  if (!failures.empty()) {
    return absl::DataLossError(absl::StrJoin(failures, "; "));
  }
  return absl::OkStatus();
}

namespace {

constexpr int kD4HubRoomId = 0x25;
constexpr int kD4RuntimeTableRoomMax = 0xFF;

constexpr char kSelectedPairLowSha256[] =
    "917d061e96d303b8d34f15cee482083ec77ae9e8784e6a36a3d1778de153963d";
constexpr char kSelectedPairHighSha256[] =
    "c94564667a77edbafa1f48c99451406258bee185b469603e93780b7a36f713d1";

constexpr std::array<const char*, 4> kNativeAttributeSources = {
    "Dungeons/Collision/CollisionTablesExpanded.asm",
    "Dungeons/wall_profile_selector.asm",
    "Dungeons/Data/wall_profiles/wall_profiles.asm",
    "Dungeons/Collision/water_collision.asm",
};

using RawObjectRecord = std::array<uint8_t, 3>;
using RawDoorRecord = std::array<uint8_t, 2>;
using LayerRecordKey = std::pair<int, RawObjectRecord>;

struct DecodedD4Object {
  int obj_id = 0;
  int x = 0;
  int y = 0;
  int size = 0;
  int layer = 0;
  RawObjectRecord raw = {0, 0, 0};
};

struct DecodedD4Sprite {
  int spr_id = 0;
  int x = 0;
  int y = 0;
  int subtype = 0;
  int layer = 0;
};

struct ParsedD4ObjectStream {
  std::array<uint8_t, 2> header = {0, 0};
  std::array<std::vector<RawObjectRecord>, 3> lists;
  std::vector<RawDoorRecord> doors;
  bool has_door_marker = false;
};

struct D4HubContacts {
  int abi_version = 0;
  std::array<uint16_t, 12> words{};
};

struct D4DerivedStates {
  std::vector<uint8_t> low;
  std::vector<uint8_t> high;
};

class ScopedCustomObjectsDisabled {
 public:
  ScopedCustomObjectsDisabled()
      : previous_(core::FeatureFlags::get().kEnableCustomObjects) {
    core::FeatureFlags::get().kEnableCustomObjects = false;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }

  ~ScopedCustomObjectsDisabled() {
    core::FeatureFlags::get().kEnableCustomObjects = previous_;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }

  ScopedCustomObjectsDisabled(const ScopedCustomObjectsDisabled&) = delete;
  ScopedCustomObjectsDisabled& operator=(const ScopedCustomObjectsDisabled&) =
      delete;

 private:
  bool previous_ = false;
};

absl::StatusOr<std::string> ReadBinaryFile(const fs::path& path,
                                           absl::string_view label) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    return absl::NotFoundError(
        absl::StrFormat("%s not found: %s", label, path.string()));
  }
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Cannot open %s: %s", label, path.string()));
  }
  std::string content{std::istreambuf_iterator<char>(input),
                      std::istreambuf_iterator<char>()};
  if (!input.good() && !input.eof()) {
    return absl::DataLossError(
        absl::StrFormat("Failed reading %s: %s", label, path.string()));
  }
  return content;
}

std::string BytesToString(std::span<const uint8_t> bytes) {
  return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::vector<uint8_t> StringToBytes(std::string_view text) {
  return std::vector<uint8_t>(text.begin(), text.end());
}

uint32_t ReadU24LE(std::span<const uint8_t> data, size_t offset) {
  return static_cast<uint32_t>(data[offset]) |
         (static_cast<uint32_t>(data[offset + 1]) << 8) |
         (static_cast<uint32_t>(data[offset + 2]) << 16);
}

uint16_t ReadU16LE(std::span<const uint8_t> data, size_t offset) {
  return static_cast<uint16_t>(data[offset]) |
         (static_cast<uint16_t>(data[offset + 1]) << 8);
}

DecodedD4Object DecodeD4Object(const RawObjectRecord& rec, int layer) {
  const uint8_t b1 = rec[0];
  const uint8_t b2 = rec[1];
  const uint8_t b3 = rec[2];
  DecodedD4Object obj;
  obj.layer = layer;
  obj.raw = rec;
  if (b1 >= 0xFC) {
    obj.obj_id = (b3 & 0x3F) | 0x100;
    obj.x = ((b2 & 0xF0) >> 4) | ((b1 & 0x03) << 4);
    obj.y = ((b2 & 0x0F) << 2) | ((b3 & 0xC0) >> 6);
    obj.size = 0;
  } else if (b3 >= 0xF8) {
    obj.obj_id =
        (static_cast<int>(b3) << 4) | 0x80 | (((b2 & 0x03) << 2) + (b1 & 0x03));
    obj.x = (b1 & 0xFC) >> 2;
    obj.y = (b2 & 0xFC) >> 2;
    obj.size = ((b1 & 0x03) << 2) | (b2 & 0x03);
  } else {
    obj.obj_id = b3;
    obj.x = (b1 & 0xFC) >> 2;
    obj.y = (b2 & 0xFC) >> 2;
    obj.size = ((b1 & 0x03) << 2) | (b2 & 0x03);
  }
  return obj;
}

int RecordObjectId(const RawObjectRecord& rec) {
  return DecodeD4Object(rec, 0).obj_id;
}

std::pair<int, int> RecordXY(const RawObjectRecord& rec) {
  const DecodedD4Object obj = DecodeD4Object(rec, 0);
  return {obj.x, obj.y};
}

int RecordSize(const RawObjectRecord& rec) {
  return rec[0] >= 0xFC ? 0 : (((rec[0] & 0x03) << 2) | (rec[1] & 0x03));
}

std::vector<uint8_t> EncodeD4ObjectStream(const ParsedD4ObjectStream& stream) {
  std::vector<uint8_t> out;
  out.push_back(stream.header[0]);
  out.push_back(stream.header[1]);
  for (int layer = 0; layer < 3; ++layer) {
    for (const auto& rec : stream.lists[layer]) {
      out.push_back(rec[0]);
      out.push_back(rec[1]);
      out.push_back(rec[2]);
    }
    if (layer == 2 && (!stream.doors.empty() || stream.has_door_marker)) {
      out.push_back(0xF0);
      out.push_back(0xFF);
      for (const auto& door : stream.doors) {
        out.push_back(door[0]);
        out.push_back(door[1]);
      }
    }
    out.push_back(0xFF);
    out.push_back(0xFF);
  }
  return out;
}

absl::StatusOr<ParsedD4ObjectStream> ParseD4ObjectStreamStrict(
    std::span<const uint8_t> raw) {
  ASSIGN_OR_RETURN(const auto extent, zelda3::InspectDungeonObjectBytes(
                                          raw,
                                          /*expanded_records=*/false));
  if (extent.size != raw.size() || raw.size() < 8) {
    return absl::FailedPreconditionError(
        "room stream must round-trip without trailing bytes");
  }
  ParsedD4ObjectStream stream;
  stream.header = {raw[0], raw[1]};
  size_t pos = 2;
  int layer = 0;
  bool in_doors = false;
  while (pos + 1 < raw.size() && layer < 3) {
    const uint8_t b1 = raw[pos];
    const uint8_t b2 = raw[pos + 1];
    if (b1 == 0xFF && b2 == 0xFF) {
      pos += 2;
      ++layer;
      in_doors = false;
      continue;
    }
    if (!in_doors && b1 == 0xF0 && b2 == 0xFF) {
      if (layer != 2) {
        return absl::FailedPreconditionError(
            "room stream must round-trip without trailing bytes");
      }
      stream.has_door_marker = true;
      in_doors = true;
      pos += 2;
      continue;
    }
    if (in_doors) {
      stream.doors.push_back({b1, b2});
      pos += 2;
      continue;
    }
    if (pos + 2 >= raw.size()) {
      return absl::FailedPreconditionError(
          "room stream must round-trip without trailing bytes");
    }
    stream.lists[layer].push_back({b1, b2, raw[pos + 2]});
    pos += 3;
  }
  if (layer != 3 || pos != raw.size()) {
    return absl::FailedPreconditionError(
        "room stream must round-trip without trailing bytes");
  }
  const std::vector<uint8_t> round_tripped = EncodeD4ObjectStream(stream);
  if (round_tripped.size() != raw.size() ||
      !std::equal(round_tripped.begin(), round_tripped.end(), raw.begin())) {
    return absl::FailedPreconditionError(
        "room stream must round-trip without trailing bytes");
  }
  return stream;
}

std::map<RawObjectRecord, int> CountRecords(
    const std::vector<RawObjectRecord>& records) {
  std::map<RawObjectRecord, int> counts;
  for (const auto& rec : records) {
    ++counts[rec];
  }
  return counts;
}

std::map<RawObjectRecord, int> SubtractCounts(
    const std::map<RawObjectRecord, int>& lhs,
    const std::map<RawObjectRecord, int>& rhs) {
  std::map<RawObjectRecord, int> diff;
  for (const auto& [rec, count] : lhs) {
    const auto it = rhs.find(rec);
    const int rhs_count = it == rhs.end() ? 0 : it->second;
    if (count > rhs_count) {
      diff[rec] = count - rhs_count;
    }
  }
  return diff;
}

absl::StatusOr<std::vector<RawObjectRecord>> RemoveRecordCounts(
    const std::vector<RawObjectRecord>& records,
    const std::map<RawObjectRecord, int>& counts) {
  std::map<RawObjectRecord, int> pending = counts;
  std::vector<RawObjectRecord> kept;
  kept.reserve(records.size());
  for (const auto& rec : records) {
    auto it = pending.find(rec);
    if (it != pending.end() && it->second > 0) {
      --it->second;
    } else {
      kept.push_back(rec);
    }
  }
  for (const auto& [rec, remaining] : pending) {
    if (remaining > 0) {
      return absl::FailedPreconditionError(
          "saved room changed a state-owned record");
    }
  }
  return kept;
}

absl::StatusOr<D4DerivedStates> DeriveD4States(
    std::span<const uint8_t> saved_raw,
    std::span<const uint8_t> selected_low_raw,
    std::span<const uint8_t> selected_high_raw) {
  ASSIGN_OR_RETURN(const auto saved, ParseD4ObjectStreamStrict(saved_raw));
  ASSIGN_OR_RETURN(const auto low, ParseD4ObjectStreamStrict(selected_low_raw));
  ASSIGN_OR_RETURN(const auto high,
                   ParseD4ObjectStreamStrict(selected_high_raw));
  if (saved.header != low.header || low.header != high.header) {
    return absl::FailedPreconditionError(
        "water-kit floor/layout header changed");
  }
  if (low.doors != high.doors || saved.doors != low.doors ||
      low.has_door_marker != high.has_door_marker ||
      saved.has_door_marker != low.has_door_marker) {
    return absl::FailedPreconditionError("water-kit door contacts changed");
  }

  ParsedD4ObjectStream derived_high_stream;
  derived_high_stream.header = saved.header;
  derived_high_stream.doors = saved.doors;
  derived_high_stream.has_door_marker = saved.has_door_marker;

  for (int layer = 0; layer < 3; ++layer) {
    const auto before = CountRecords(low.lists[layer]);
    const auto after = CountRecords(high.lists[layer]);
    const auto removed = SubtractCounts(before, after);
    const auto added = SubtractCounts(after, before);

    ASSIGN_OR_RETURN(const auto before_common,
                     RemoveRecordCounts(low.lists[layer], removed));
    ASSIGN_OR_RETURN(const auto after_common,
                     RemoveRecordCounts(high.lists[layer], added));
    if (before_common != after_common) {
      return absl::FailedPreconditionError(
          "selected states reorder common geometry");
    }

    const auto actual = CountRecords(saved.lists[layer]);
    for (const auto& [rec, count] : removed) {
      const auto it = actual.find(rec);
      const int actual_count = it == actual.end() ? 0 : it->second;
      if (actual_count != count) {
        return absl::FailedPreconditionError(
            "state-owned record missing or duplicated");
      }
    }
    for (const auto& [rec, count] : added) {
      const auto it = actual.find(rec);
      if (it != actual.end() && it->second > 0) {
        return absl::FailedPreconditionError(
            "saved canonical room already contains High geometry");
      }
    }

    ASSIGN_OR_RETURN(auto kept,
                     RemoveRecordCounts(saved.lists[layer], removed));

    std::map<RawObjectRecord, int> pending = added;
    std::vector<RawObjectRecord> additions;
    for (const auto& rec : high.lists[layer]) {
      auto it = pending.find(rec);
      if (it != pending.end() && it->second > 0) {
        --it->second;
        additions.push_back(rec);
      }
    }
    std::vector<RawObjectRecord> expected_high = before_common;
    expected_high.insert(expected_high.end(), additions.begin(),
                         additions.end());
    if (expected_high != high.lists[layer]) {
      return absl::FailedPreconditionError(
          "selected High requires an unsupported insertion order");
    }
    kept.insert(kept.end(), additions.begin(), additions.end());
    derived_high_stream.lists[layer] = std::move(kept);
  }

  std::vector<uint8_t> result = EncodeD4ObjectStream(derived_high_stream);
  if (saved_raw.size() == selected_low_raw.size() &&
      std::equal(saved_raw.begin(), saved_raw.end(),
                 selected_low_raw.begin()) &&
      (result.size() != selected_high_raw.size() ||
       !std::equal(result.begin(), result.end(), selected_high_raw.begin()))) {
    return absl::FailedPreconditionError(
        "selected High requires an unsupported insertion order");
  }
  RETURN_IF_ERROR(ParseD4ObjectStreamStrict(result).status());
  return D4DerivedStates{
      .low = std::vector<uint8_t>(saved_raw.begin(), saved_raw.end()),
      .high = std::move(result),
  };
}

absl::StatusOr<std::set<int>> ComputeSurfaceCells(
    std::span<const uint8_t> raw, const std::set<int>& families) {
  ASSIGN_OR_RETURN(const auto stream, ParseD4ObjectStreamStrict(raw));
  std::set<int> cells;
  for (const auto& rec : stream.lists[1]) {
    const DecodedD4Object obj = DecodeD4Object(rec, 1);
    if (families.count(obj.obj_id) == 0) {
      continue;
    }
    const int width = 4 * (((obj.size >> 2) & 0x03) + 1);
    const int height = 4 * ((obj.size & 0x03) + 1);
    if (obj.x + width > 64 || obj.y + height > 64) {
      return absl::FailedPreconditionError(
          "selected water superblock exceeds the room");
    }
    for (int yy = obj.y; yy < obj.y + height; ++yy) {
      for (int xx = obj.x; xx < obj.x + width; ++xx) {
        cells.insert(yy * 64 + xx);
      }
    }
  }
  return cells;
}

std::set<int> RecoveryClearanceCells() {
  constexpr std::array<std::array<int, 4>, 6> kBoxes = {{
      {48, 104, 168, 136},
      {112, 245, 128, 288},
      {248, 176, 264, 192},
      {248, 224, 264, 240},
      {104, 288, 120, 304},
      {104, 336, 120, 352},
  }};
  std::set<int> cells;
  for (const auto& box : kBoxes) {
    for (int y = box[1] / 8; y < (box[3] + 7) / 8; ++y) {
      for (int x = box[0] / 8; x < (box[2] + 7) / 8; ++x) {
        cells.insert(y * 64 + x);
        cells.insert(4096 + y * 64 + x);
      }
    }
  }
  return cells;
}

absl::Status ValidateNorthWaterBudget(std::span<const uint8_t> raw) {
  ASSIGN_OR_RETURN(const auto stream, ParseD4ObjectStreamStrict(raw));
  std::vector<std::pair<int, int>> entries;
  int index = 0;
  for (int layer = 0; layer < 3; ++layer) {
    for (const auto& rec : stream.lists[layer]) {
      const int id = RecordObjectId(rec);
      if (id == 0x133 || id == 0x135) {
        entries.emplace_back(index, id);
      }
      ++index;
    }
  }
  if (entries.size() > 4) {
    return absl::FailedPreconditionError(
        "native north-water entries exceed four-word storage");
  }
  int max_stairs = -1;
  int min_hops = -1;
  for (const auto& [entry_index, id] : entries) {
    if (id == 0x133) {
      max_stairs = std::max(max_stairs, entry_index);
    } else if (id == 0x135) {
      min_hops = min_hops < 0 ? entry_index : std::min(min_hops, entry_index);
    }
  }
  if (max_stairs >= 0 && min_hops >= 0 && max_stairs > min_hops) {
    return absl::FailedPreconditionError(
        "native133 must precede135 across all object lists");
  }
  return absl::OkStatus();
}

bool IsHex64(absl::string_view token) {
  if (token.size() != 64) {
    return false;
  }
  return std::all_of(token.begin(), token.end(), [](char ch) {
    return absl::ascii_isxdigit(static_cast<unsigned char>(ch));
  });
}

absl::StatusOr<std::pair<std::string, std::string>>
ParseSelectedPairSha256Override(absl::string_view value) {
  const size_t comma = value.find(',');
  if (comma == absl::string_view::npos ||
      value.find(',', comma + 1) != absl::string_view::npos) {
    return absl::InvalidArgumentError(
        "--selected-pair-sha256 must be <64-hex-low>,<64-hex-high>");
  }
  const absl::string_view low = value.substr(0, comma);
  const absl::string_view high = value.substr(comma + 1);
  if (!IsHex64(low) || !IsHex64(high)) {
    return absl::InvalidArgumentError(
        "--selected-pair-sha256 must be <64-hex-low>,<64-hex-high>");
  }
  return std::make_pair(absl::AsciiStrToLower(low),
                        absl::AsciiStrToLower(high));
}

absl::Status ValidateSelectedPair(std::span<const uint8_t> low_raw,
                                  std::span<const uint8_t> high_raw,
                                  absl::string_view expected_low_sha,
                                  absl::string_view expected_high_sha) {
  const std::string low_sha =
      core::ComputeSourceArtifactSha256(BytesToString(low_raw));
  const std::string high_sha =
      core::ComputeSourceArtifactSha256(BytesToString(high_raw));
  if (low_sha != expected_low_sha || high_sha != expected_high_sha) {
    return absl::FailedPreconditionError(
        "unqualified Room25 state transformation");
  }
  RETURN_IF_ERROR(ValidateNorthWaterBudget(low_raw));
  RETURN_IF_ERROR(ValidateNorthWaterBudget(high_raw));

  std::set<int> wanted;
  constexpr std::array<std::array<int, 4>, 2> kInsetBoxes = {{
      {22, 26, 50, 40},
      {6, 40, 58, 58},
  }};
  for (const auto& box : kInsetBoxes) {
    for (int y = box[1]; y < box[3]; ++y) {
      for (int x = box[0]; x < box[2]; ++x) {
        wanted.insert(y * 64 + x);
      }
    }
  }
  ASSIGN_OR_RETURN(const auto high, ParseD4ObjectStreamStrict(high_raw));
  ASSIGN_OR_RETURN(const auto c9_cells, ComputeSurfaceCells(high_raw, {0xC9}));
  ASSIGN_OR_RETURN(const auto d9_cells, ComputeSurfaceCells(high_raw, {0xD9}));
  bool only_c9_d9_on_layer1 = true;
  for (const auto& rec : high.lists[1]) {
    const int id = RecordObjectId(rec);
    if (id != 0xC9 && id != 0xD9) {
      only_c9_d9_on_layer1 = false;
      break;
    }
  }
  if (c9_cells != wanted || d9_cells != wanted || wanted.size() != 1328 ||
      !only_c9_d9_on_layer1) {
    return absl::FailedPreconditionError(
        "moving water is not the selected one-Tile8 inset");
  }
  return absl::OkStatus();
}

std::vector<std::string_view> SplitLines(std::string_view text) {
  std::vector<std::string_view> lines;
  size_t pos = 0;
  while (pos <= text.size()) {
    const size_t newline = text.find('\n', pos);
    std::string_view line = newline == std::string_view::npos
                                ? text.substr(pos)
                                : text.substr(pos, newline - pos);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    lines.push_back(line);
    if (newline == std::string_view::npos) {
      break;
    }
    pos = newline + 1;
  }
  return lines;
}

std::string CollapseWhitespace(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  bool in_space = false;
  for (char ch : input) {
    if (absl::ascii_isspace(static_cast<unsigned char>(ch))) {
      if (!out.empty() && !in_space) {
        out.push_back(' ');
      }
      in_space = true;
    } else {
      out.push_back(ch);
      in_space = false;
    }
  }
  if (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

bool LineMatchesIncbin(std::string_view line, std::string_view label,
                       std::string_view filename) {
  const std::string prefix = absl::StrCat(label, ":");
  if (!absl::StartsWith(line, prefix)) {
    return false;
  }
  std::string_view rest = line.substr(prefix.size());
  if (rest.empty() ||
      !absl::ascii_isspace(static_cast<unsigned char>(rest[0]))) {
    return false;
  }
  rest = absl::StripLeadingAsciiWhitespace(rest);
  if (!absl::StartsWith(rest, "incbin")) {
    return false;
  }
  rest.remove_prefix(6);
  if (rest.empty() ||
      !absl::ascii_isspace(static_cast<unsigned char>(rest[0]))) {
    return false;
  }
  rest = absl::StripAsciiWhitespace(rest);
  const std::string expected =
      absl::StrCat("\"Dungeons/generated/d4_water/", filename, "\"");
  return rest == expected;
}

absl::Status ValidateNativeSources(const fs::path& root,
                                   std::string* control_asm_bytes) {
  for (const char* rel : kNativeAttributeSources) {
    std::error_code ec;
    if (!fs::is_regular_file(root / rel, ec) || ec) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Room25 native source missing: %s", rel));
    }
  }
  const fs::path control_path = root / "Dungeons/d4_water_control.asm";
  ASSIGN_OR_RETURN(const std::string controller,
                   ReadBinaryFile(control_path, "D4 water control ASM"));
  const auto lines = SplitLines(controller);

  // Match (?ms)^D4Water_ApplyCollision:\s*\{(.*?)^\} and extract .pointer..next.
  bool awaiting_open_brace = false;
  bool in_routine = false;
  bool found_closing_brace = false;
  bool in_pointer = false;
  bool found_pointer_section = false;
  std::string joined_ops;
  for (const std::string_view line : lines) {
    if (!in_routine) {
      if (awaiting_open_brace) {
        const std::string_view trimmed = absl::StripAsciiWhitespace(line);
        if (trimmed.empty()) {
          continue;
        }
        awaiting_open_brace = false;
        if (trimmed.front() == '{') {
          in_routine = true;
          continue;
        }
      }
      if (absl::StartsWith(line, "D4Water_ApplyCollision:")) {
        const std::string_view after =
            absl::StripLeadingAsciiWhitespace(line.substr(23));
        if (after.empty()) {
          awaiting_open_brace = true;
        } else if (after.front() == '{') {
          in_routine = true;
        }
      }
      continue;
    }
    if (!line.empty() && line.front() == '}') {
      found_closing_brace = true;
      break;
    }
    if (found_pointer_section) {
      continue;
    }
    const std::string_view trimmed = absl::StripAsciiWhitespace(line);
    if (!in_pointer) {
      if (trimmed == ".pointer") {
        in_pointer = true;
      }
      continue;
    }
    if (trimmed == ".next") {
      found_pointer_section = true;
      continue;
    }
    const size_t semi = line.find(';');
    const std::string_view code = absl::StripAsciiWhitespace(
        semi == std::string_view::npos ? line : line.substr(0, semi));
    if (!code.empty()) {
      if (!joined_ops.empty()) {
        joined_ops.push_back(' ');
      }
      absl::StrAppend(&joined_ops, code);
    }
  }

  const std::string first_ops = CollapseWhitespace(joined_ops);
  constexpr std::string_view kRequiredFirst =
      "STA.b $08 SEP #$20 LDA.b #$50 : STA.b $0A REP #$20 "
      "LDY.w #$0000 LDA.b [$08],Y : CMP.w #$FFFF : BEQ .done "
      "TAX LDY.w #$0003 ";
  if (!found_closing_brace || !found_pointer_section ||
      !absl::StartsWith(first_ops, kRequiredFirst)) {
    return absl::FailedPreconditionError(
        "Room25 native-only collision requires empty-table loader admission");
  }

  constexpr std::array<std::pair<const char*, const char*>, 4> kIncbinChecks = {
      {{"D4Water25Low", "25-low.bin"},
       {"D4Water25High", "25-high.bin"},
       {"D4Water25LowCollision", "25-low-collision.bin"},
       {"D4Water25HighCollision", "25-high-collision.bin"}}};
  for (const auto& check : kIncbinChecks) {
    const char* label = check.first;
    const char* filename = check.second;
    const bool matched =
        std::any_of(lines.begin(), lines.end(), [&](std::string_view line) {
          return LineMatchesIncbin(line, label, filename);
        });
    if (!matched) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "%s still consumes an ungenerated state/profile", label));
    }
  }
  if (control_asm_bytes != nullptr) {
    *control_asm_bytes = controller;
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<uint8_t>> ReadSavedRoom25Input(const Rom& rom) {
  const auto data = std::span<const uint8_t>(rom.data(), rom.size());
  if (data.size() <= static_cast<size_t>(zelda3::kRoomHeaderPointerBank) ||
      data.size() < static_cast<size_t>(zelda3::kRoomHeaderPointer) + 3) {
    return absl::FailedPreconditionError("ROM too small for room header table");
  }
  const uint32_t header_table_pc =
      SnesToPc(ReadU24LE(data, zelda3::kRoomHeaderPointer));
  const size_t ptr_slot = static_cast<size_t>(header_table_pc) +
                          static_cast<size_t>(kD4HubRoomId) * 2;
  if (ptr_slot + 2 > data.size()) {
    return absl::FailedPreconditionError(
        "Room25 header pointer table out of range");
  }
  const uint32_t header_snes =
      (static_cast<uint32_t>(data[zelda3::kRoomHeaderPointerBank]) << 16) |
      ReadU16LE(data, ptr_slot);
  const uint32_t header_pc = SnesToPc(header_snes);
  if (static_cast<size_t>(header_pc) + 14 > data.size()) {
    return absl::FailedPreconditionError("Room25 header data out of range");
  }
  const auto header = data.subspan(header_pc, 14);
  if (header[0] != 0x90 || header[2] != 0x01 || header[4] != 0x00 ||
      header[5] != 0x00 || header[6] != 0x00 || header[10] != 0x34) {
    return absl::FailedPreconditionError(
        "Room25 BG/collision/blockset/tag/effect/stair context changed");
  }
  ASSIGN_OR_RETURN(const auto record,
                   zelda3::ReadDungeonObjectStream(rom, kD4HubRoomId));
  return record.encoded_stream;
}

absl::Status ValidateLegacyCollision(Rom* rom) {
  const auto data = std::span<const uint8_t>(rom->data(), rom->size());
  const size_t slot =
      static_cast<size_t>(zelda3::kCustomCollisionRoomPointers) +
      static_cast<size_t>(kD4HubRoomId) * 3;
  if (slot + 3 > data.size()) {
    return absl::FailedPreconditionError(
        "ROM too small for custom collision pointer table");
  }
  const uint32_t snes_ptr = ReadU24LE(data, slot);
  if (snes_ptr == 0) {
    return absl::OkStatus();
  }
  const uint32_t pc_ptr = SnesToPc(snes_ptr);
  if (pc_ptr < static_cast<uint32_t>(zelda3::kCustomCollisionDataPosition) ||
      pc_ptr >= static_cast<uint32_t>(zelda3::kCustomCollisionDataSoftEnd)) {
    return absl::FailedPreconditionError(
        "Room25 custom collision pointer is outside the safe collision region");
  }
  ASSIGN_OR_RETURN(const auto collision_map,
                   zelda3::LoadCustomCollisionMap(rom, kD4HubRoomId));
  for (size_t offset = 0; offset < collision_map.tiles.size(); ++offset) {
    if (collision_map.HasOverride(offset) &&
        collision_map.tiles[offset] != 0xF5) {
      return absl::FailedPreconditionError(
          "Room25 has unqualified physical custom collision");
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<DecodedD4Sprite>> DecodeSpriteStreamStrict(
    std::span<const uint8_t> raw) {
  if (raw.size() < 2 || raw.back() != 0xFF) {
    return absl::FailedPreconditionError("D4 hub truncated sprite stream");
  }
  std::vector<DecodedD4Sprite> sprites;
  size_t pos = 1;  // Skip SortSprites byte.
  while (pos < raw.size()) {
    const uint8_t b1 = raw[pos];
    if (b1 == 0xFF) {
      return sprites;
    }
    if (pos + 2 >= raw.size()) {
      return absl::FailedPreconditionError("D4 hub truncated sprite record");
    }
    const uint8_t b2 = raw[pos + 1];
    const uint8_t b3 = raw[pos + 2];
    sprites.push_back(DecodedD4Sprite{
        .spr_id = b3,
        .x = b2 & 0x1F,
        .y = b1 & 0x1F,
        .subtype = ((b2 & 0xE0) >> 5) + ((b1 & 0x60) >> 2),
        .layer = (b1 & 0x80) >> 7,
    });
    pos += 3;
  }
  return absl::FailedPreconditionError("D4 hub sprite stream lacks terminator");
}

absl::StatusOr<D4HubContacts> ValidatedHubContacts(const Rom& rom) {
  ASSIGN_OR_RETURN(const auto obj_record,
                   zelda3::ReadDungeonObjectStream(rom, kD4HubRoomId));
  ASSIGN_OR_RETURN(const auto parsed_objs,
                   ParseD4ObjectStreamStrict(obj_record.encoded_stream));
  std::vector<DecodedD4Object> objects;
  for (int layer = 0; layer < 3; ++layer) {
    for (const auto& rec : parsed_objs.lists[layer]) {
      objects.push_back(DecodeD4Object(rec, layer));
    }
  }

  ASSIGN_OR_RETURN(const auto spr_record,
                   zelda3::ReadDungeonSpriteStream(rom, kD4HubRoomId));
  ASSIGN_OR_RETURN(const auto sprites,
                   DecodeSpriteStreamStrict(spr_record.encoded_stream));

  auto unique_object = [&](int obj_id) -> absl::StatusOr<DecodedD4Object> {
    std::vector<DecodedD4Object> found;
    for (const auto& obj : objects) {
      if (obj.obj_id == obj_id) {
        found.push_back(obj);
      }
    }
    if (found.size() != 1 || found[0].layer != 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "D4 hub role %03X needs exactly one layer0 record", obj_id));
    }
    return found[0];
  };
  auto unique_sprite = [&](int spr_id) -> absl::StatusOr<DecodedD4Sprite> {
    std::vector<DecodedD4Sprite> found;
    for (const auto& spr : sprites) {
      if (spr.spr_id == spr_id) {
        found.push_back(spr);
      }
    }
    if (found.size() != 1 || found[0].layer != 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "D4 hub role %03X needs exactly one layer0 record", spr_id));
    }
    return found[0];
  };

  std::vector<DecodedD4Sprite> supplies;
  std::vector<DecodedD4Sprite> valves;
  for (const auto& spr : sprites) {
    if (spr.spr_id == 0x21) {
      supplies.push_back(spr);
    } else if (spr.spr_id == 0x04) {
      valves.push_back(spr);
    }
  }

  int abi_version = 0;
  DecodedD4Sprite remote;
  DecodedD4Sprite manual;
  if (supplies.size() == 1 && valves.size() == 1) {
    abi_version = 1;
    remote = supplies[0];
    manual = valves[0];
  } else if (supplies.empty() && valves.size() == 2) {
    abi_version = 2;
    std::sort(valves.begin(), valves.end(),
              [](const DecodedD4Sprite& a, const DecodedD4Sprite& b) {
                return std::tie(a.y, a.x) < std::tie(b.y, b.x);
              });
    remote = valves[0];
    manual = valves[1];
    if (remote.y == manual.y) {
      return absl::FailedPreconditionError(
          "D4 paired valves need distinct north/south stations");
    }
    ASSIGN_OR_RETURN(const auto baby, unique_sprite(0x39));
    if (baby.subtype != 0) {
      return absl::FailedPreconditionError(
          "D4 paired valves require ordinary Baby39 subtype0");
    }
  } else {
    return absl::FailedPreconditionError(
        "D4 hub needs one supply21 plus valve04, or two paired valve04 "
        "records");
  }

  if (remote.layer != 0 || manual.layer != 0) {
    return absl::FailedPreconditionError("D4 hub actors require layer0");
  }
  ASSIGN_OR_RETURN(const auto hatch, unique_object(0x124));
  RETURN_IF_ERROR(unique_object(0x11F).status());
  if (remote.subtype != 0 || manual.subtype != 0) {
    return absl::FailedPreconditionError(
        "D4 hub actors require ordinary subtype0");
  }
  if (remote.x < 0 || remote.x > 31 || remote.y < 0 || remote.y > 31 ||
      manual.x < 0 || manual.x > 31 || manual.y < 0 || manual.y > 31) {
    return absl::FailedPreconditionError("D4 hub actor outside Tile16 grid");
  }
  if (hatch.x < 0 || hatch.x > 63 || hatch.y < 0 || hatch.y > 63) {
    return absl::FailedPreconditionError("D4 hub hatch outside Tile8 grid");
  }

  constexpr int kOx = (kD4HubRoomId & 15) * 512;
  constexpr int kOy = (kD4HubRoomId >> 4) * 512;
  constexpr int kMouthX = 104;
  constexpr int kMouthY = 112;
  constexpr int kCatchX0 = 48;
  constexpr int kCatchY0 = 104;
  constexpr int kCatchX1 = 152;
  constexpr int kCatchY1 = 120;
  const int remote_dy = (abi_version == 1) ? 5 : 0;

  const std::array<uint16_t, 12> words = {
      static_cast<uint16_t>(kOx + remote.x * 16),
      static_cast<uint16_t>(kOy + remote.y * 16 + remote_dy),
      static_cast<uint16_t>(kOx + manual.x * 16),
      static_cast<uint16_t>(kOy + manual.y * 16),
      static_cast<uint16_t>(kOx + hatch.x * 8),
      static_cast<uint16_t>(kOy + hatch.y * 8),
      static_cast<uint16_t>(kOx + kMouthX),
      static_cast<uint16_t>(kOy + kMouthY),
      static_cast<uint16_t>(kOx + kCatchX0),
      static_cast<uint16_t>(kOx + kCatchX1 + 1),
      static_cast<uint16_t>(kOy + kCatchY0),
      static_cast<uint16_t>(kOy + kCatchY1 + 1),
  };
  const int expected_remote_y = (abi_version == 1) ? 101 : 96;
  const std::array<uint16_t, 12> expected = {
      static_cast<uint16_t>(kOx + 112),
      static_cast<uint16_t>(kOy + expected_remote_y),
      static_cast<uint16_t>(kOx + 112),
      static_cast<uint16_t>(kOy + 240),
      static_cast<uint16_t>(kOx + 104),
      static_cast<uint16_t>(kOy + 72),
      static_cast<uint16_t>(kOx + 104),
      static_cast<uint16_t>(kOy + 112),
      static_cast<uint16_t>(kOx + 48),
      static_cast<uint16_t>(kOx + 153),
      static_cast<uint16_t>(kOy + 104),
      static_cast<uint16_t>(kOy + 121),
  };
  if (words != expected) {
    return absl::FailedPreconditionError(
        "saved actors/hatch moved outside the qualified recovery contacts");
  }
  return D4HubContacts{.abi_version = abi_version, .words = words};
}

absl::StatusOr<std::vector<LayerRecordKey>> SelectedRoom25Contacts(
    std::span<const uint8_t> low_raw) {
  ASSIGN_OR_RETURN(const auto stream, ParseD4ObjectStreamStrict(low_raw));
  constexpr std::array<std::tuple<int, int, int>, 5> kWanted = {{
      {0x11F, 24, 8},
      {0x124, 13, 9},
      {0x129, 12, 27},
      {0xFEE, 6, 49},
      {0xFEF, 55, 49},
  }};
  for (const auto& [ident, want_x, want_y] : kWanted) {
    std::vector<LayerRecordKey> found;
    for (int layer = 0; layer < 3; ++layer) {
      for (const auto& rec : stream.lists[layer]) {
        if (RecordObjectId(rec) == ident) {
          found.emplace_back(layer, rec);
        }
      }
    }
    if (found.size() != 1 || found[0].first != 0 ||
        RecordXY(found[0].second) != std::make_pair(want_x, want_y)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("selected Room25 contact %03X changed", ident));
    }
  }
  std::vector<std::pair<int, int>> ports;
  for (const auto& rec : stream.lists[0]) {
    if (RecordObjectId(rec) == 0x132) {
      ports.push_back(RecordXY(rec));
    }
  }
  std::sort(ports.begin(), ports.end());
  const std::vector<std::pair<int, int>> expected_ports = {{12, 39}, {30, 25}};
  if (ports != expected_ports) {
    return absl::FailedPreconditionError(
        "selected Room25 dry service ports changed");
  }
  for (int layer = 0; layer < 3; ++layer) {
    for (const auto& rec : stream.lists[layer]) {
      const int id = RecordObjectId(rec);
      if (id == 0x133 || id == 0x135 || id == 0xC9 || id == 0xD9 ||
          id == 0xE7) {
        return absl::FailedPreconditionError(
            "selected canonical Low contains wet-state objects");
      }
    }
  }
  std::vector<LayerRecordKey> protected_records;
  for (int layer = 0; layer < 3; ++layer) {
    for (const auto& rec : stream.lists[layer]) {
      const int id = RecordObjectId(rec);
      if (id != 0x005 && id != 0x03A && id != 0x03E) {
        protected_records.emplace_back(layer, rec);
      }
    }
  }
  return protected_records;
}

absl::StatusOr<std::map<std::pair<int, int>, std::set<int>>>
TraceSavedRoom25InProcess(Rom* rom, const ParsedD4ObjectStream& saved) {
  RETURN_IF_ERROR(zelda3::ObjectDimensionTable::Get().LoadFromRom(rom));
  ScopedCustomObjectsDisabled custom_objects_disabled;

  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, kD4HubRoomId);
  room.LoadObjects();
  RETURN_IF_ERROR(room.object_load_status());

  std::vector<std::tuple<int, int, RawObjectRecord>> flattened;
  for (int layer = 0; layer < 3; ++layer) {
    for (size_t idx = 0; idx < saved.lists[layer].size(); ++idx) {
      flattened.emplace_back(layer, static_cast<int>(idx),
                             saved.lists[layer][idx]);
    }
  }
  const auto& room_objects = room.GetTileObjects();
  if (room_objects.size() != flattened.size()) {
    return absl::FailedPreconditionError(
        "incomplete native object paint trace");
  }

  std::vector<zelda3::ObjectDrawer::TileTrace> trace;
  zelda3::ObjectDrawer drawer(rom, kD4HubRoomId, nullptr);
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);
  drawer.SetRoomFloorGraphics(room.floor1(), room.floor2());
  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::map<std::pair<int, int>, std::set<int>> writes;
  for (size_t global_index = 0; global_index < flattened.size();
       ++global_index) {
    const auto& [layer, layer_index, rec] = flattened[global_index];
    const auto& room_obj = room_objects[global_index];
    const auto [rec_x, rec_y] = RecordXY(rec);
    if (static_cast<int>(room_obj.GetLayerValue()) != layer ||
        static_cast<int>(room_obj.id_) != RecordObjectId(rec) ||
        static_cast<int>(room_obj.x_) != rec_x ||
        static_cast<int>(room_obj.y_) != rec_y ||
        static_cast<int>(room_obj.size_) != RecordSize(rec)) {
      return absl::FailedPreconditionError(
          "paint trace does not describe the saved room");
    }
    if (zelda3::DrawRoutineRegistry::Get().GetRoutineIdForObject(
            room_obj.id_) == zelda3::DrawRoutineIds::kNothing) {
      return absl::FailedPreconditionError(
          "incomplete native object paint trace");
    }
    trace.clear();
    zelda3::RoomObject obj = room_obj;
    obj.SetRom(rom);
    RETURN_IF_ERROR(drawer.DrawObject(obj, bg1, bg2, palette_group, nullptr));
    if (trace.empty()) {
      return absl::FailedPreconditionError(
          "untraced object in controlled room");
    }
    std::set<int> cells;
    for (const auto& tile : trace) {
      if (tile.x_tile < 0 || tile.x_tile >= 64 || tile.y_tile < 0 ||
          tile.y_tile >= 64 || (tile.layer != 0 && tile.layer != 1)) {
        return absl::FailedPreconditionError(
            "native trace cell outside the two room maps");
      }
      cells.insert(static_cast<int>(tile.layer) * 4096 +
                   static_cast<int>(tile.y_tile) * 64 +
                   static_cast<int>(tile.x_tile));
    }
    writes[{layer, layer_index}] = std::move(cells);
  }
  return writes;
}

absl::Status ValidatePaintTraceClearance(
    const ParsedD4ObjectStream& saved,
    const std::map<std::pair<int, int>, std::set<int>>& writes,
    const std::set<int>& controlled_cells,
    const std::vector<LayerRecordKey>& protected_records,
    const std::vector<LayerRecordKey>& baseline_records) {
  std::map<LayerRecordKey, int> actual;
  for (int layer = 0; layer < 3; ++layer) {
    for (const auto& rec : saved.lists[layer]) {
      ++actual[{layer, rec}];
    }
  }
  std::map<LayerRecordKey, int> expected;
  std::set<LayerRecordKey> protected_set;
  for (const auto& key : protected_records) {
    ++expected[key];
    protected_set.insert(key);
  }
  for (const auto& [key, count] : expected) {
    const auto it = actual.find(key);
    if (it == actual.end() || it->second != count) {
      return absl::FailedPreconditionError(
          "protected water-kit contact missing or duplicated");
    }
  }

  std::map<LayerRecordKey, int> baseline;
  for (const auto& key : baseline_records) {
    ++baseline[key];
  }
  for (int layer = 0; layer < 3; ++layer) {
    for (size_t idx = 0; idx < saved.lists[layer].size(); ++idx) {
      const LayerRecordKey key{layer, saved.lists[layer][idx]};
      bool retained_baseline = false;
      if (auto it = baseline.find(key);
          it != baseline.end() && it->second > 0) {
        --it->second;
        retained_baseline = true;
      }
      if (protected_set.count(key) > 0 || retained_baseline) {
        continue;
      }
      const auto write_it = writes.find({layer, static_cast<int>(idx)});
      if (write_it == writes.end()) {
        return absl::FailedPreconditionError(
            "incomplete native object paint trace");
      }
      for (int cell : write_it->second) {
        if (controlled_cells.count(cell) > 0) {
          return absl::FailedPreconditionError(
              "saved object overlaps state-owned water/contact cells");
        }
      }
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<D4DerivedStates> PrepareSavedRoom25(
    Rom* rom, std::span<const uint8_t> saved_raw,
    std::span<const uint8_t> selected_low_raw,
    std::span<const uint8_t> selected_high_raw) {
  ASSIGN_OR_RETURN(const auto protected_records,
                   SelectedRoom25Contacts(selected_low_raw));
  RETURN_IF_ERROR(SelectedRoom25Contacts(saved_raw).status());

  auto count_state_families = [](std::span<const uint8_t> raw)
      -> absl::StatusOr<std::map<LayerRecordKey, int>> {
    ASSIGN_OR_RETURN(const auto stream, ParseD4ObjectStreamStrict(raw));
    std::map<LayerRecordKey, int> counts;
    for (int layer = 0; layer < 3; ++layer) {
      for (const auto& rec : stream.lists[layer]) {
        const int id = RecordObjectId(rec);
        if (id == 0xC9 || id == 0xDB || id == 0xD9 || id == 0xE7 ||
            id == 0x132 || id == 0x133 || id == 0x135) {
          ++counts[{layer, rec}];
        }
      }
    }
    return counts;
  };
  ASSIGN_OR_RETURN(const auto saved_state_records,
                   count_state_families(saved_raw));
  ASSIGN_OR_RETURN(const auto low_state_records,
                   count_state_families(selected_low_raw));
  if (saved_state_records != low_state_records) {
    return absl::FailedPreconditionError(
        "saved room adds or changes an unbound state surface");
  }

  ASSIGN_OR_RETURN(
      const auto derived,
      DeriveD4States(saved_raw, selected_low_raw, selected_high_raw));
  ASSIGN_OR_RETURN(const auto saved_stream,
                   ParseD4ObjectStreamStrict(saved_raw));
  ASSIGN_OR_RETURN(const auto selected_low_stream,
                   ParseD4ObjectStreamStrict(selected_low_raw));

  std::vector<LayerRecordKey> baseline_records;
  for (int layer = 0; layer < 3; ++layer) {
    for (const auto& rec : selected_low_stream.lists[layer]) {
      baseline_records.emplace_back(layer, rec);
    }
  }
  ASSIGN_OR_RETURN(const auto writes,
                   TraceSavedRoom25InProcess(rom, saved_stream));
  RETURN_IF_ERROR(
      ValidatePaintTraceClearance(saved_stream, writes, /*controlled_cells=*/{},
                                  protected_records, baseline_records));

  std::set<LayerRecordKey> protected_set(protected_records.begin(),
                                         protected_records.end());
  std::set<int> controlled;
  for (const auto& [pos, cells] : writes) {
    const LayerRecordKey key{pos.first,
                             saved_stream.lists[pos.first][pos.second]};
    if (protected_set.count(key) > 0) {
      controlled.insert(cells.begin(), cells.end());
    }
  }
  ASSIGN_OR_RETURN(const auto high_surface,
                   ComputeSurfaceCells(selected_high_raw, {0xC9, 0xE7}));
  for (int cell : high_surface) {
    controlled.insert(cell);
    controlled.insert(cell + 4096);
  }
  const auto clearance = RecoveryClearanceCells();
  controlled.insert(clearance.begin(), clearance.end());

  RETURN_IF_ERROR(ValidatePaintTraceClearance(
      saved_stream, writes, controlled, protected_records, baseline_records));
  return derived;
}

std::vector<DecodedD4Object> ScanRoomObjectsForTables(
    std::span<const uint8_t> data, int room_id) {
  std::vector<DecodedD4Object> out;
  if (data.size() < static_cast<size_t>(zelda3::kRoomObjectPointer) + 3) {
    return out;
  }
  const uint32_t table_pc =
      SnesToPc(ReadU24LE(data, zelda3::kRoomObjectPointer));
  const size_t ptr_pc =
      static_cast<size_t>(table_pc) + static_cast<size_t>(room_id) * 3;
  if (ptr_pc + 3 > data.size()) {
    return out;
  }
  const uint32_t stream_pc = SnesToPc(ReadU24LE(data, ptr_pc));
  size_t pos = static_cast<size_t>(stream_pc) + 2;
  int layer = 0;
  bool in_door_list = false;
  int guard = 0;
  while (pos + 1 < data.size() && guard < 0x8000) {
    ++guard;
    const uint8_t b1 = data[pos];
    const uint8_t b2 = data[pos + 1];
    if (b1 == 0xFF && b2 == 0xFF) {
      pos += 2;
      ++layer;
      in_door_list = false;
      if (layer == 3) {
        break;
      }
      continue;
    }
    if (b1 == 0xF0 && b2 == 0xFF) {
      pos += 2;
      in_door_list = true;
      continue;
    }
    if (in_door_list) {
      pos += 2;
      continue;
    }
    if (pos + 2 >= data.size()) {
      break;
    }
    const uint8_t b3 = data[pos + 2];
    pos += 3;
    out.push_back(DecodeD4Object({b1, b2, b3}, layer));
  }
  return out;
}

std::vector<DecodedD4Sprite> ScanRoomSpritesForTables(
    std::span<const uint8_t> data, int room_id) {
  std::vector<DecodedD4Sprite> out;
  if (data.size() < static_cast<size_t>(zelda3::kRoomsSpritePointer) + 2) {
    return out;
  }
  const uint32_t table_snes =
      0x090000u | ReadU16LE(data, zelda3::kRoomsSpritePointer);
  const uint32_t table_pc = SnesToPc(table_snes);
  const size_t ptr_off =
      static_cast<size_t>(table_pc) + static_cast<size_t>(room_id) * 2;
  if (ptr_off + 2 > data.size()) {
    return out;
  }
  const uint32_t stream_snes = 0x090000u | ReadU16LE(data, ptr_off);
  const uint32_t stream_pc = SnesToPc(stream_snes);
  size_t pos = static_cast<size_t>(stream_pc) + 1;
  int guard = 0;
  while (pos + 2 < data.size() && guard < 512) {
    ++guard;
    const uint8_t b1 = data[pos];
    if (b1 == 0xFF) {
      break;
    }
    const uint8_t b2 = data[pos + 1];
    const uint8_t b3 = data[pos + 2];
    out.push_back(DecodedD4Sprite{
        .spr_id = b3,
        .x = b2 & 0x1F,
        .y = b1 & 0x1F,
        .subtype = ((b2 & 0xE0) >> 5) + ((b1 & 0x60) >> 2),
        .layer = (b1 & 0x80) >> 7,
    });
    pos += 3;
  }
  return out;
}

struct SwitchTargetEntry {
  int marker_id = 0;
  int obj_x = 0;
  int obj_y = 0;
  int tx = 0;
  int ty = 0;
};

std::string RenderWaterGateRuntimeTablesAsm(const Rom& rom,
                                            const D4HubContacts& contacts) {
  const auto data = std::span<const uint8_t>(rom.data(), rom.size());
  constexpr std::array<int, 2> kOverlayIds = {0xC9, 0xD9};
  constexpr std::array<int, 3> kMarkerIds = {0x124, 0x137, 0x135};

  std::map<int, std::vector<DecodedD4Object>> overlays;
  std::map<int, std::vector<SwitchTargetEntry>> targets;

  const int room_limit =
      std::min(zelda3::kNumberOfRooms, kD4RuntimeTableRoomMax + 1);
  for (int room_id = 0; room_id < room_limit; ++room_id) {
    const auto objects = ScanRoomObjectsForTables(data, room_id);
    const auto sprites = ScanRoomSpritesForTables(data, room_id);

    std::vector<DecodedD4Object> room_overlays;
    for (const auto& obj : objects) {
      if (obj.obj_id == kOverlayIds[0] || obj.obj_id == kOverlayIds[1]) {
        room_overlays.push_back(obj);
      }
    }
    if (!room_overlays.empty()) {
      overlays[room_id] = std::move(room_overlays);
    }

    std::vector<DecodedD4Sprite> switches;
    for (const auto& spr : sprites) {
      if (spr.spr_id == 0x21 || spr.spr_id == 0x04) {
        switches.push_back(spr);
      }
    }
    if (!switches.empty()) {
      std::vector<DecodedD4Object> candidates;
      for (const auto& obj : objects) {
        if (obj.obj_id == kMarkerIds[0] || obj.obj_id == kMarkerIds[1] ||
            obj.obj_id == kMarkerIds[2]) {
          candidates.push_back(obj);
        }
      }
      if (!candidates.empty()) {
        const int sx_obj = switches[0].x * 2;
        const int sy_obj = switches[0].y * 2;
        auto marker_pri = [&](int id) {
          for (size_t i = 0; i < kMarkerIds.size(); ++i) {
            if (kMarkerIds[i] == id) {
              return static_cast<int>(i);
            }
          }
          return 999;
        };
        std::stable_sort(
            candidates.begin(), candidates.end(),
            [&](const DecodedD4Object& a, const DecodedD4Object& b) {
              const auto rank = [&](const DecodedD4Object& obj) {
                return std::tuple<int, int, int, int>(
                    marker_pri(obj.obj_id),
                    std::abs(obj.x - sx_obj) + std::abs(obj.y - sy_obj), obj.y,
                    obj.x);
              };
              return rank(a) < rank(b);
            });
        std::vector<SwitchTargetEntry> room_targets;
        room_targets.reserve(candidates.size());
        for (const auto& obj : candidates) {
          room_targets.push_back(SwitchTargetEntry{
              .marker_id = obj.obj_id,
              .obj_x = obj.x,
              .obj_y = obj.y,
              .tx = (obj.x << 2) & 0xFF,
              .ty = (obj.y << 2) & 0xFF,
          });
        }
        targets[room_id] = std::move(room_targets);
      }
    }
  }

  std::string out;
  absl::StrAppend(&out, "; Auto-generated. Do not edit manually.\n");
  absl::StrAppend(&out,
                  "; Generated by "
                  "Scripts/Generate/generate_water_gate_runtime_tables.py\n");
  absl::StrAppend(&out, "; Source ROM: editor-authored base ROM\n");
  absl::StrAppend(&out, "; Overlay object IDs: $C9, $D9\n");
  absl::StrAppend(&out,
                  "; Target marker IDs (priority): $0124, $0137, $0135\n\n");

  absl::StrAppend(&out, "WaterOverlayData_Empty:\n{\n  db $FF, $FF\n}\n\n");

  absl::StrAppend(&out, "WaterOverlayRoomTable:\n{\n");
  absl::StrAppend(&out, "  ; db room_id, dw pointer\n");
  for (const auto& [room_id, entries] : overlays) {
    absl::StrAppend(
        &out, absl::StrFormat("  db $%02X : dw WaterOverlayData_Room%02X\n",
                              room_id, room_id));
  }
  absl::StrAppend(&out, "  db $FF\n}\n\n");

  for (const auto& [room_id, entries] : overlays) {
    absl::StrAppend(
        &out, absl::StrFormat("WaterOverlayData_Room%02X:\n{\n", room_id));
    for (const auto& obj : entries) {
      absl::StrAppend(
          &out, absl::StrFormat("  db $%02X, $%02X, $%02X ; id=$%04X x=%d y=%d "
                                "size=%d layer=%d\n",
                                obj.raw[0], obj.raw[1], obj.raw[2], obj.obj_id,
                                obj.x, obj.y, obj.size, obj.layer));
    }
    absl::StrAppend(&out, "  db $FF, $FF\n}\n\n");
  }

  absl::StrAppend(&out, "ZoraBabySwitchTargetTable:\n{\n");
  absl::StrAppend(&out, "  ; db room_id, target_x_px, target_y_px\n");
  for (const auto& [room_id, room_targets] : targets) {
    for (const auto& entry : room_targets) {
      absl::StrAppend(
          &out,
          absl::StrFormat(
              "  db $%02X, $%02X, $%02X ; marker=$%04X obj=(%d,%d)\n", room_id,
              entry.tx, entry.ty, entry.marker_id, entry.obj_x, entry.obj_y));
    }
  }
  absl::StrAppend(&out, "  db $FF\n}\n");

  absl::StrAppend(
      &out,
      absl::StrFormat(
          "\n; Room25 typed contacts ABI%d; Tile8 objects, Tile16 actors.\n",
          contacts.abi_version));
  absl::StrAppend(
      &out,
      "; RemoteXY,ManualXY,HatchXY,MouthXY,CatchXmin/Xend/Ymin/Yend\n"
      "D4HubContacts:\n"
      "D4HubContactsBound = 1\n");
  absl::StrAppend(
      &out, absl::StrFormat("  db $%02X, $01\n  dw ", contacts.abi_version));
  for (size_t i = 0; i < contacts.words.size(); ++i) {
    if (i > 0) {
      absl::StrAppend(&out, ", ");
    }
    absl::StrAppend(&out, absl::StrFormat("$%04X", contacts.words[i]));
  }
  absl::StrAppend(&out, "\n");
  return out;
}

absl::Status RejectSymlinkPath(const fs::path& path, absl::string_view label) {
  std::error_code ec;
  const auto status = fs::symlink_status(path, ec);
  if (ec && ec != std::errc::no_such_file_or_directory) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cannot inspect %s %s: %s", label, path.string(), ec.message()));
  }
  if (!ec && fs::is_symlink(status)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Refusing symlink %s: %s", label, path.string()));
  }
  return absl::OkStatus();
}

absl::Status CheckOutputDirectoryCandidate(const fs::path& path,
                                           absl::string_view label) {
  std::error_code ec;
  const auto status = fs::symlink_status(path, ec);
  if (ec == std::errc::no_such_file_or_directory) {
    return absl::OkStatus();
  }
  if (ec) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cannot inspect %s %s: %s", label, path.string(), ec.message()));
  }
  if (fs::is_symlink(status)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Refusing symlink %s: %s", label, path.string()));
  }
  if (!fs::is_directory(status)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("%s is not a directory: %s", label, path.string()));
  }
  return absl::OkStatus();
}

absl::StatusOr<fs::path> NormalizeWeakPath(const fs::path& path) {
  if (path.empty()) {
    return absl::InvalidArgumentError("Artifact path cannot be empty");
  }
  std::error_code absolute_ec;
  const fs::path absolute = fs::absolute(path, absolute_ec);
  if (absolute_ec) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cannot normalize path %s: %s", path.string(), absolute_ec.message()));
  }
  std::error_code canonical_ec;
  const fs::path canonical = fs::weakly_canonical(absolute, canonical_ec);
  if (canonical_ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot safely resolve path %s: %s", absolute.string(),
                        canonical_ec.message()));
  }
  return canonical.lexically_normal();
}

absl::StatusOr<bool> WeakPathsAlias(const fs::path& lhs, const fs::path& rhs) {
  ASSIGN_OR_RETURN(const fs::path normalized_lhs, NormalizeWeakPath(lhs));
  ASSIGN_OR_RETURN(const fs::path normalized_rhs, NormalizeWeakPath(rhs));
  if (normalized_lhs == normalized_rhs) {
    return true;
  }
  std::error_code equivalent_ec;
  const bool equivalent =
      fs::equivalent(normalized_lhs, normalized_rhs, equivalent_ec);
  if (!equivalent_ec) {
    return equivalent;
  }
  std::error_code lhs_exists_ec;
  std::error_code rhs_exists_ec;
  const bool lhs_exists = fs::exists(normalized_lhs, lhs_exists_ec);
  const bool rhs_exists = fs::exists(normalized_rhs, rhs_exists_ec);
  if (lhs_exists_ec || rhs_exists_ec || (lhs_exists && rhs_exists)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Could not safely compare paths %s and %s: %s", normalized_lhs.string(),
        normalized_rhs.string(), equivalent_ec.message()));
  }
  return false;
}

absl::Status RejectWeakArtifactRomAliases(
    absl::string_view option_name, const fs::path& artifact_path,
    const resources::CommandInvocationContext& invocation_context) {
  if (invocation_context.active_rom_path.has_value() &&
      !invocation_context.active_rom_path->empty()) {
    ASSIGN_OR_RETURN(
        const bool aliases_active_rom,
        WeakPathsAlias(artifact_path, *invocation_context.active_rom_path));
    if (aliases_active_rom) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s path aliases the active ROM; choose a separate artifact file: %s",
          option_name, artifact_path.string()));
    }
  }
  if (invocation_context.source_rom_path.has_value() &&
      !invocation_context.source_rom_path->empty()) {
    ASSIGN_OR_RETURN(
        const bool aliases_source_rom,
        WeakPathsAlias(artifact_path, *invocation_context.source_rom_path));
    if (aliases_source_rom) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s path aliases the source ROM; choose a separate artifact file: %s",
          option_name, artifact_path.string()));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<bool> IsPathUnderDirectory(const fs::path& candidate,
                                          const fs::path& directory) {
  ASSIGN_OR_RETURN(const fs::path norm_candidate, NormalizeWeakPath(candidate));
  ASSIGN_OR_RETURN(const fs::path norm_directory, NormalizeWeakPath(directory));
  auto collect_parts = [](const fs::path& p) {
    std::vector<fs::path> parts;
    for (const auto& part : p) {
      if (!part.empty() && part != ".") {
        parts.push_back(part);
      }
    }
    return parts;
  };
  const auto cand_parts = collect_parts(norm_candidate);
  const auto dir_parts = collect_parts(norm_directory);
  if (dir_parts.empty() || cand_parts.size() < dir_parts.size()) {
    return false;
  }
  return std::equal(dir_parts.begin(), dir_parts.end(), cand_parts.begin());
}

absl::StatusOr<std::optional<std::string>> ReadOptionalExistingFile(
    const fs::path& path) {
  std::error_code ec;
  const auto status = fs::symlink_status(path, ec);
  if (ec == std::errc::no_such_file_or_directory) {
    return std::nullopt;
  }
  if (ec) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cannot inspect output target %s: %s", path.string(), ec.message()));
  }
  if (fs::is_symlink(status) || !fs::is_regular_file(status)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Output target must be a regular file: %s", path.string()));
  }
  ASSIGN_OR_RETURN(std::string content, ReadBinaryFile(path, "output target"));
  return content;
}

}  // namespace

absl::Status DungeonRoomStatesDeriveCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"output"}));
  const auto output = parser.GetString("output");
  if (!output.has_value() || output->empty()) {
    return absl::InvalidArgumentError("--output requires a non-empty folder");
  }
  if (parser.HasFlag("root")) {
    const auto root = parser.GetString("root");
    if (!root.has_value() || root->empty()) {
      return absl::InvalidArgumentError("--root requires a value");
    }
  }
  if (parser.HasFlag("room-state") ||
      parser.GetString("room-state").has_value()) {
    return absl::InvalidArgumentError(
        "--room-state is not supported by dungeon-room-states-derive");
  }
  if (parser.HasFlag("selected-pair-sha256") ||
      parser.GetString("selected-pair-sha256").has_value()) {
    const auto sha_override = parser.GetString("selected-pair-sha256");
    if (!sha_override.has_value() || sha_override->empty()) {
      return absl::InvalidArgumentError(
          "--selected-pair-sha256 requires <low_sha256>,<high_sha256>");
    }
    RETURN_IF_ERROR(ParseSelectedPairSha256Override(*sha_override).status());
  }
  return ValidateRoomStateArgs(parser);
}

absl::Status DungeonRoomStatesDeriveCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  return ExecuteWithContext(rom, parser, formatter, {});
}

absl::Status DungeonRoomStatesDeriveCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  const bool dry_run = parser.HasFlag("dry-run");

  std::string expected_low_sha = kSelectedPairLowSha256;
  std::string expected_high_sha = kSelectedPairHighSha256;
  bool used_selected_pair_override = false;
  if (const auto sha_override = parser.GetString("selected-pair-sha256");
      sha_override.has_value()) {
    ASSIGN_OR_RETURN(const auto parsed_override,
                     ParseSelectedPairSha256Override(*sha_override));
    expected_low_sha = parsed_override.first;
    expected_high_sha = parsed_override.second;
    used_selected_pair_override = true;
  }

  fs::path root;
  if (const auto root_arg = parser.GetString("root"); root_arg.has_value()) {
    root = fs::path(*root_arg);
  } else if (const fs::path code_root = ProjectCodeRoot(project_);
             !code_root.empty()) {
    root = code_root;
  } else {
    return absl::InvalidArgumentError(
        "--root is required when --project-context does not provide a code "
        "folder");
  }
  std::error_code ec;
  root = fs::weakly_canonical(fs::absolute(root, ec), ec);
  if (ec || !fs::is_directory(root, ec)) {
    return absl::NotFoundError(
        absl::StrFormat("Project root is not a folder: %s", root.string()));
  }

  const fs::path output_dir =
      fs::absolute(fs::path(*parser.GetString("output")), ec)
          .lexically_normal();
  if (ec) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid --output path: %s", ec.message()));
  }
  RETURN_IF_ERROR(
      CheckOutputDirectoryCandidate(output_dir, "output directory"));
  RETURN_IF_ERROR(CheckOutputDirectoryCandidate(output_dir / "d4_water",
                                                "d4_water output directory"));

  // Step 1: Validate native attribute sources and d4_water_control.asm guard.
  std::string control_asm_bytes;
  RETURN_IF_ERROR(ValidateNativeSources(root, &control_asm_bytes));
  const fs::path control_asm_path =
      fs::weakly_canonical(root / "Dungeons/d4_water_control.asm", ec);
  if (ec) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cannot resolve %s: %s",
        (root / "Dungeons/d4_water_control.asm").string(), ec.message()));
  }

  // Step 2: Load selected Room 0x25 Low/High templates (via RoomStateManifest
  // when --room-states is supplied, else pinned Data/Rooms/d4_water/*.bin).
  // The pinned template SHA-256 check stays enabled in both paths unless an
  // explicit --selected-pair-sha256 test override is supplied.
  std::vector<uint8_t> low_template;
  std::vector<uint8_t> high_template;
  std::vector<fs::path> read_only_inputs;
  bool used_manifest = false;
  std::string manifest_path_str;
  std::optional<bool> low_matches_saved;

  if (parser.GetString("room-states").has_value()) {
    ASSIGN_OR_RETURN(const auto inputs, LoadRoomStateInputs(parser, project_));
    used_manifest = true;
    manifest_path_str = inputs.manifest_path.string();
    const zelda3::RoomStateSet* room_set =
        inputs.manifest.FindRoom(kD4HubRoomId);
    if (room_set == nullptr) {
      return absl::FailedPreconditionError(
          "Room-state manifest does not define room 0x25");
    }
    auto reject_generated_state_path =
        [&](const zelda3::RoomStateSource& src, absl::string_view state_name,
            absl::string_view kind) -> absl::Status {
      if (src.native || src.file.empty()) {
        return absl::OkStatus();
      }
      const fs::path resolved_path = inputs.root / fs::path(src.file);
      ASSIGN_OR_RETURN(
          const bool under_root_generated,
          IsPathUnderDirectory(resolved_path, root / "Dungeons/generated"));
      ASSIGN_OR_RETURN(const bool under_state_root_generated,
                       IsPathUnderDirectory(
                           resolved_path, inputs.root / "Dungeons/generated"));
      if (under_root_generated || under_state_root_generated) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Room 0x25 manifest state '%s' %s file resolves under "
            "Dungeons/generated/ (%s); templates must come from canonical "
            "source inputs, not generated outputs",
            state_name, kind, src.file));
      }
      return absl::OkStatus();
    };
    for (const auto& state : room_set->states) {
      RETURN_IF_ERROR(
          reject_generated_state_path(state.objects, state.name, "objects"));
      RETURN_IF_ERROR(reject_generated_state_path(state.collision, state.name,
                                                  "collision"));
    }
    auto find_state_name =
        [&](std::string_view primary,
            std::string_view fallback) -> absl::StatusOr<std::string> {
      if (room_set->FindState(primary) != nullptr) {
        return std::string(primary);
      }
      if (room_set->FindState(fallback) != nullptr) {
        return std::string(fallback);
      }
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x25 manifest entry requires state '%s' (or '%s')", primary,
          fallback));
    };
    ASSIGN_OR_RETURN(const auto low_name, find_state_name("low", "drained"));
    ASSIGN_OR_RETURN(const auto high_name, find_state_name("high", "flooded"));
    ASSIGN_OR_RETURN(const auto resolved_low,
                     zelda3::ResolveRoomState(inputs.manifest, kD4HubRoomId,
                                              low_name, inputs.root));
    ASSIGN_OR_RETURN(const auto resolved_high,
                     zelda3::ResolveRoomState(inputs.manifest, kD4HubRoomId,
                                              high_name, inputs.root));
    if (!resolved_low.has_object_stream() ||
        !resolved_high.has_object_stream()) {
      return absl::FailedPreconditionError(
          "Room 0x25 manifest low/high templates must reference object stream "
          "files");
    }
    ASSIGN_OR_RETURN(low_matches_saved,
                     zelda3::RoomStateObjectsMatchSaved(*rom, resolved_low));
    low_template = resolved_low.object_stream;
    high_template = resolved_high.object_stream;
    read_only_inputs.push_back(fs::weakly_canonical(inputs.manifest_path, ec));
    read_only_inputs.push_back(fs::weakly_canonical(
        inputs.root / resolved_low.definition.objects.file, ec));
    read_only_inputs.push_back(fs::weakly_canonical(
        inputs.root / resolved_high.definition.objects.file, ec));
  } else {
    const fs::path low_path = root / "Data/Rooms/d4_water/25-low.bin";
    const fs::path high_path = root / "Data/Rooms/d4_water/25-high.bin";
    ASSIGN_OR_RETURN(const std::string low_str,
                     ReadBinaryFile(low_path, "Room25 Low template"));
    ASSIGN_OR_RETURN(const std::string high_str,
                     ReadBinaryFile(high_path, "Room25 High template"));
    low_template = StringToBytes(low_str);
    high_template = StringToBytes(high_str);
    read_only_inputs.push_back(fs::weakly_canonical(low_path, ec));
    read_only_inputs.push_back(fs::weakly_canonical(high_path, ec));
  }
  RETURN_IF_ERROR(ValidateSelectedPair(low_template, high_template,
                                       expected_low_sha, expected_high_sha));

  // Step 3-6: Validate Room 0x25 header/stream, legacy custom collision,
  // typed hub contacts, state delta, and in-process native object paint trace.
  ASSIGN_OR_RETURN(const auto saved_room25, ReadSavedRoom25Input(*rom));
  RETURN_IF_ERROR(ValidateLegacyCollision(rom));
  ASSIGN_OR_RETURN(const auto contacts, ValidatedHubContacts(*rom));
  ASSIGN_OR_RETURN(
      const auto derived,
      PrepareSavedRoom25(rom, saved_room25, low_template, high_template));

  // Step 7: Validate empty collision run tables via RoomStateManifest decoder
  // and render water_gate_runtime_tables.asm with D4HubContacts appended.
  const std::array<uint8_t, 2> empty_collision_bytes = {0xFF, 0xFF};
  ASSIGN_OR_RETURN(const auto decoded_runs,
                   zelda3::DecodeRoomStateCollisionRuns(empty_collision_bytes));
  if (!decoded_runs.empty()) {
    return absl::InternalError(
        "Empty collision terminator decoded non-zero runs");
  }
  const std::string empty_collision_str = BytesToString(empty_collision_bytes);
  const std::string runtime_tables_asm =
      RenderWaterGateRuntimeTablesAsm(*rom, contacts);

  // Publish order: generated bins first, consuming ASM include last.
  const std::vector<std::pair<std::string, std::string>> planned_outputs = {
      {"d4_water/25-low.bin", BytesToString(derived.low)},
      {"d4_water/25-high.bin", BytesToString(derived.high)},
      {"d4_water/25-low-collision.bin", empty_collision_str},
      {"d4_water/25-high-collision.bin", empty_collision_str},
      {"water_gate_runtime_tables.asm", runtime_tables_asm},
  };

  const std::string rom_bytes(reinterpret_cast<const char*>(rom->data()),
                              rom->size());
  const std::string source_sha256 =
      core::ComputeSourceArtifactSha256(rom_bytes);

  std::vector<fs::path> writable_targets;
  writable_targets.reserve(planned_outputs.size());
  for (const auto& [rel_name, content] : planned_outputs) {
    const fs::path target = (output_dir / rel_name).lexically_normal();
    RETURN_IF_ERROR(RejectSymlinkPath(target, "output file"));
    RETURN_IF_ERROR(
        RejectWeakArtifactRomAliases("output", target, invocation_context));
    writable_targets.push_back(target);
  }

  std::vector<fs::path> read_only_targets;
  std::optional<fs::path> guarded_source_rom;
  if (invocation_context.source_rom_path.has_value() &&
      !invocation_context.source_rom_path->empty()) {
    std::error_code rom_ec;
    const fs::path resolved_rom =
        fs::weakly_canonical(*invocation_context.source_rom_path, rom_ec);
    if (!rom_ec && fs::is_regular_file(resolved_rom, rom_ec)) {
      guarded_source_rom = resolved_rom;
      read_only_targets.push_back(resolved_rom);
    }
  }
  read_only_targets.push_back(control_asm_path);
  for (const auto& input_path : read_only_inputs) {
    if (!input_path.empty() &&
        std::find(read_only_targets.begin(), read_only_targets.end(),
                  input_path) == read_only_targets.end()) {
      read_only_targets.push_back(input_path);
    }
  }

  // Validate no target aliases an input or another target using weakly
  // canonical paths so both --dry-run and pre-mkdir write mode work when
  // output_dir or output_dir/d4_water does not yet exist.
  {
    std::vector<fs::path> all_paths = writable_targets;
    all_paths.insert(all_paths.end(), read_only_targets.begin(),
                     read_only_targets.end());
    for (size_t i = 0; i < writable_targets.size(); ++i) {
      for (size_t j = i + 1; j < all_paths.size(); ++j) {
        ASSIGN_OR_RETURN(const bool aliases,
                         WeakPathsAlias(writable_targets[i], all_paths[j]));
        if (aliases) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Output target %s aliases %s", writable_targets[i].string(),
              all_paths[j].string()));
        }
      }
    }
  }

  const core::SourceArtifactPublisherLabels labels{
      .subject = "D4 water-room derived artifact",
      .published_file = "derived D4 water-room artifact",
  };

  if (!dry_run) {
    std::error_code mkdir_ec;
    fs::create_directories(output_dir / "d4_water", mkdir_ec);
    if (mkdir_ec) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "Cannot create output directory %s: %s",
          (output_dir / "d4_water").string(), mkdir_ec.message()));
    }
    RETURN_IF_ERROR(RejectSymlinkPath(output_dir, "output directory"));
    RETURN_IF_ERROR(RejectSymlinkPath(output_dir / "d4_water",
                                      "d4_water output directory"));
    for (const auto& target : writable_targets) {
      RETURN_IF_ERROR(RejectSymlinkPath(target, "output file"));
      RETURN_IF_ERROR(resources::RejectArtifactRomAliases("output", target,
                                                          invocation_context));
    }

    ASSIGN_OR_RETURN(auto lock,
                     core::AcquireSourceArtifactPublicationLock(
                         writable_targets, labels, read_only_targets));

    std::vector<core::SourceArtifactUpdate> updates;
    updates.reserve(planned_outputs.size() + 2);
    std::string expected_primary_sha256;
    if (guarded_source_rom.has_value()) {
      updates.push_back(core::SourceArtifactUpdate{
          .target = *guarded_source_rom,
          .before = rom_bytes,
          .after = rom_bytes,
      });
      expected_primary_sha256 = source_sha256;
      updates.push_back(core::SourceArtifactUpdate{
          .target = control_asm_path,
          .before = control_asm_bytes,
          .after = control_asm_bytes,
      });
    } else {
      updates.push_back(core::SourceArtifactUpdate{
          .target = control_asm_path,
          .before = control_asm_bytes,
          .after = control_asm_bytes,
      });
      expected_primary_sha256 =
          core::ComputeSourceArtifactSha256(control_asm_bytes);
    }

    for (size_t i = 0; i < planned_outputs.size(); ++i) {
      ASSIGN_OR_RETURN(auto existing,
                       ReadOptionalExistingFile(writable_targets[i]));
      updates.push_back(core::SourceArtifactUpdate{
          .target = writable_targets[i],
          .before = std::move(existing),
          .after = planned_outputs[i].second,
      });
    }

    RETURN_IF_ERROR(core::PublishSourceArtifacts(*lock, std::move(updates),
                                                 expected_primary_sha256));
  }

  formatter.AddField("enabled", true);
  formatter.AddField("dry_run", dry_run);
  formatter.AddField("source_sha256", source_sha256);
  formatter.AddField("selected_pair_sha256",
                     absl::StrCat(expected_low_sha, ",", expected_high_sha));
  formatter.AddField("selected_pair_sha256_override",
                     used_selected_pair_override);
  formatter.AddField("files", static_cast<int>(planned_outputs.size()));
  if (used_manifest) {
    formatter.AddField("manifest", manifest_path_str);
    if (low_matches_saved.has_value()) {
      formatter.AddField("low_matches_saved", *low_matches_saved);
    }
  }
  formatter.BeginObject("generated_sha256");
  for (const auto& [rel_name, content] : planned_outputs) {
    formatter.AddField(rel_name, core::ComputeSourceArtifactSha256(content));
  }
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
