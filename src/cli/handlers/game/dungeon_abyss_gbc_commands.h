#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ABYSS_GBC_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ABYSS_GBC_COMMANDS_H_

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "zelda3/dungeon/abyss_gbc_style.h"

namespace yaze {
namespace project {
struct YazeProject;
}  // namespace project

namespace cli {
namespace handlers {

// Finds Oracle's generated Abyss GBC data: --abyss-dir when given, otherwise
// <code_folder>/Dungeons/Data/abyss_gbc from `project` (or from the file named
// by --project-context when `project` is null).
absl::StatusOr<std::filesystem::path> ResolveAbyssGbcDataDir(
    const resources::ArgumentParser& parser,
    const project::YazeProject* project);

// How a room renders in the Eon Abyss.
struct AbyssGbcRoomView {
  std::string style_name;
  int style_id = 0;
  bool assigned = false;  // The room is in this style in styles.json.
  bool voter = false;
  // false when coverage.json predates the styles.json assignment, so the
  // built ROM does not draw the room this way yet.
  bool generated = false;
  zelda3::abyss_gbc::StyleView view;
};

// The GBC substitution for `room_id`: `style_override` when non-empty,
// otherwise the room's styles.json style. nullopt when the room has no style
// (it keeps its SNES look in the Eon Abyss too).
absl::StatusOr<std::optional<AbyssGbcRoomView>> LoadAbyssGbcRoomView(
    const std::filesystem::path& data_dir, int room_id,
    std::string_view style_override);

// Show or change which Abyss GBC style draws a dungeon room.
//
// Usage:
//   dungeon-abyss-style [--abyss-dir=<dir>|--project-context=<p>]   (lists)
//   dungeon-abyss-style --room=<id> [--abyss-dir=<dir>|--project-context=<p>]
//   dungeon-abyss-style --room=<id> --set=<style|none> [--voter] [--write]
//
// Without --write a set is a dry run. With --write it edits only the room
// arrays of styles.json; rebuild the generated data afterwards with
// zelda3::abyss_gbc::kRegenerateCommand from the Oracle source folder.
class DungeonAbyssStyleCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-abyss-style"; }
  std::string GetUsage() const override {
    return "dungeon-abyss-style [--room=<id> [--set=<style|none> "
           "[--voter] [--write]]] [--abyss-dir=<dir>] "
           "[--project-context=<project.yaze>]";
  }
  bool RequiresRom() const override { return false; }

  Descriptor Describe() const override {
    auto descriptor = resources::CommandHandler::Describe();
    descriptor.summary =
        "Show or set which Eon Abyss GBC style (styles.json) draws a room";
    descriptor.entries = {
        {"room",
         "Room id (hex: 0x01F, $1F or 1F; #31 for decimal). Without it, "
         "list styles, their rooms and coverage.json drift",
         ""},
        {"set", "Style name, or none to keep the SNES look", ""},
        {"voter",
         "Put the room in 'rooms' (palette voter) instead of 'more_rooms'", ""},
        {"write", "Apply --set to styles.json (otherwise a dry run)", ""},
        {"abyss-dir", "Directory holding styles.json and coverage.json", ""},
        {"project-context",
         "Project whose code_folder holds Dungeons/Data/abyss_gbc", ""}};
    return descriptor;
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Abyss GBC Style"; }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ABYSS_GBC_COMMANDS_H_
