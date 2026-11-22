#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ROOM_STATES_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ROOM_STATES_COMMANDS_H_

#include <filesystem>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "zelda3/dungeon/room_state_manifest.h"

namespace yaze {
namespace project {
struct YazeProject;
}
namespace cli {
namespace handlers {

// Where a project keeps its room-state manifest, relative to its code folder.
inline constexpr char kDefaultRoomStateManifestPath[] =
    "Dungeons/room_states.json";

// The room-state manifest a command reads, and the folder its state files are
// relative to. Shared by dungeon-render and dungeon-room-states so both read
// the same file the same way.
struct RoomStateInputs {
  std::filesystem::path manifest_path;
  std::filesystem::path root;
  zelda3::RoomStateManifest manifest;
};

// --room-state, --room-states and --state-root each need a non-empty value.
absl::Status ValidateRoomStateArgs(const resources::ArgumentParser& parser);

// Manifest: --room-states, else <project code folder>/Dungeons/room_states.json.
// Root: --state-root, else the project code folder, else the manifest's folder.
absl::StatusOr<RoomStateInputs> LoadRoomStateInputs(
    const resources::ArgumentParser& parser,
    const project::YazeProject* project);

// Writes one state's name, conditions and sources into the open object.
void AddRoomStateDefinitionFields(resources::OutputFormatter& formatter,
                                  const zelda3::RoomStateDefinition& state);

// List the named states of a dungeon room from the room-state manifest.
//
// Usage:
//   dungeon-room-states --room=<id> [--room-states=<manifest.json>]
//           [--state-root=<dir>] [--project-context=<project.yaze>]
//           [--format=json]
//
// Every state is read and decoded. A state that cannot be decoded makes the
// command exit non-zero with an error naming the room and the state. A room
// the manifest does not list reports zero states and exits zero.
class DungeonRoomStatesCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-room-states"; }
  std::string GetUsage() const override {
    return "dungeon-room-states --room=<id> "
           "[--room-states=<manifest.json>] [--state-root=<dir>] "
           "[--project-context=<project.yaze>] [--format=json]";
  }

  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary =
        "List a room's named states (for example drained and flooded) with "
        "their save-RAM conditions and data sources; read-only";
    descriptor.entries = {
        {"room", "Room ID, decimal or 0x-hex", ""},
        {"room-states",
         "Room-state manifest JSON; defaults to Dungeons/room_states.json in "
         "the project's code folder",
         ""},
        {"state-root",
         "Folder the manifest's state files are relative to; defaults to the "
         "project's code folder, else the manifest's folder",
         ""},
        {"project-context",
         "Project file whose code folder holds the manifest and state files; "
         "place after the subcommand",
         ""}};
    return descriptor;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Dungeon Room States"; }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ROOM_STATES_COMMANDS_H_
