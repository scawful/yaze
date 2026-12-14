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
  std::string source_kind = "json";
};

// --room-state, --room-states and --state-root each need a non-empty value.
absl::Status ValidateRoomStateArgs(const resources::ArgumentParser& parser);

// Manifest: --room-states (.json or d4_water_control.asm), else
// <project code folder>/Dungeons/room_states.json, else
// <project code folder>/Dungeons/d4_water_control.asm.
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
           "[--room-states=<manifest.json|d4_water_control.asm>] "
           "[--state-root=<dir>] "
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
         "Room-state manifest JSON or Dungeons/d4_water_control.asm; defaults "
         "to Dungeons/room_states.json, then Dungeons/d4_water_control.asm in "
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

  bool RequiresRom() const override { return false; }
  bool OptionalRom() const override { return true; }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Dungeon Room States"; }
};

// Derive saved D4 water-room states and runtime tables from the canonical
// saved Low room in the ROM without mutating the ROM.
//
// Usage:
//   dungeon-room-states-derive --output=<dir> [--root=<dir>]
//           [--room-states=<manifest.json>] [--state-root=<dir>]
//           [--project-context=<project.yaze>]
//           [--selected-pair-sha256=<low,high>] [--dry-run]
//           [--format=<json|text>]
class DungeonRoomStatesDeriveCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-room-states-derive"; }
  std::string GetUsage() const override {
    return "dungeon-room-states-derive --output=<dir> [--root=<dir>] "
           "[--room-states=<manifest.json>] [--state-root=<dir>] "
           "[--project-context=<project.yaze>] "
           "[--selected-pair-sha256=<low,high>] [--dry-run] "
           "[--format=<json|text>]";
  }

  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary =
        "Derive D4 water-room state streams and runtime ASM tables from the "
        "saved canonical Room 0x25 Low stream without editing the ROM";
    descriptor.entries = {
        {"output",
         "Generated output folder (writes d4_water/25-{low,high}.bin, "
         "d4_water/25-{low,high}-collision.bin, and "
         "water_gate_runtime_tables.asm)",
         ""},
        {"root",
         "Project root holding Dungeons/ and Data/Rooms/d4_water/; defaults "
         "to the project's code folder when --project-context is given",
         ""},
        {"room-states",
         "Optional RoomStateManifest JSON supplying Room 0x25 low/high "
         "templates instead of Data/Rooms/d4_water/25-{low,high}.bin",
         ""},
        {"state-root", "Folder the manifest's state files are relative to", ""},
        {"project-context",
         "Project file whose code folder provides the default root/manifest",
         ""},
        {"selected-pair-sha256",
         "Test-only override <low_sha256>,<high_sha256> replacing the pinned "
         "Room 0x25 template hashes (echoed in JSON output)",
         ""},
        {"dry-run",
         "Run all validations and derivation without writing any files", ""}};
    return descriptor;
  }

 protected:
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Dungeon Room States Derive";
  }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ROOM_STATES_COMMANDS_H_
