#include "cli/handlers/game/dungeon_room_states_commands.h"

#include <string>
#include <system_error>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "cli/service/resources/command_context.h"
#include "core/project.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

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
  return source.native ? "native" : source.file;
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
  RoomStateInputs inputs;
  if (const auto path = parser.GetString("room-states"); path.has_value()) {
    inputs.manifest_path = fs::path(*path);
  } else if (!code_root.empty()) {
    inputs.manifest_path = code_root / kDefaultRoomStateManifestPath;
  } else {
    return absl::FailedPreconditionError(absl::StrFormat(
        "No room-state manifest: pass --room-states=<manifest.json>, or "
        "--project-context=<project.yaze> for a project that has %s in its "
        "code folder",
        kDefaultRoomStateManifestPath));
  }
  std::error_code ec;
  if (!fs::is_regular_file(inputs.manifest_path, ec)) {
    return absl::NotFoundError(absl::StrFormat(
        "Room-state manifest not found: %s", inputs.manifest_path.string()));
  }
  if (const auto root = parser.GetString("state-root"); root.has_value()) {
    inputs.root = fs::path(*root);
  } else if (!code_root.empty()) {
    inputs.root = code_root;
  } else {
    inputs.root = fs::absolute(inputs.manifest_path, ec).parent_path();
  }
  if (!fs::is_directory(inputs.root, ec)) {
    return absl::NotFoundError(absl::StrFormat(
        "Room-state root is not a folder: %s", inputs.root.string()));
  }
  ASSIGN_OR_RETURN(inputs.manifest,
                   zelda3::LoadRoomStateManifestFile(inputs.manifest_path));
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
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const auto inputs, LoadRoomStateInputs(parser, project_));

  formatter.AddField("room_id", absl::StrFormat("0x%02X", room_id));
  formatter.AddField("manifest", inputs.manifest_path.string());
  formatter.AddField("state_root", inputs.root.string());
  formatter.AddField("manifest_version", inputs.manifest.version);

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
      if (status.ok()) {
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

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
