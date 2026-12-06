#ifndef YAZE_CLI_HANDLERS_GAME_OVERWORLD_BOARD_COMMANDS_H_
#define YAZE_CLI_HANDLERS_GAME_OVERWORLD_BOARD_COMMANDS_H_

#include <string>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

/**
 * overworld-board: render the same overworld areas from two sources side by
 * side in one PNG. The sources are the loaded ROM ("after") and either a
 * second ROM (--before) or other maps in the loaded ROM (--before-maps).
 * Tile16 ids that differ get a red outline, tiles whose ids match but whose
 * rendered pixels differ get an orange one. The JSON change list uses the
 * overworld-set-tiles --changes shape. Read only.
 */
class OverworldBoardCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-board"; }
  std::string GetUsage() const override {
    return "overworld-board --maps=<hex,...> (--before=<rom> | "
           "--before-maps=<hex,...>) --out=<board.png> [--crop=x,y,w,h] "
           "[--scale=1..4] [--layout=horizontal|vertical] "
           "[--labels=BEFORE,AFTER] [--highlight=outline|fill|none] "
           "[--seams=auto|on|off] [--source-root=<dir>] "
           "[--graphics-preview=on|off|<manifest.json>] "
           "[--before-graphics-preview=on|off|<manifest.json>] "
           "[--max-changes=256]";
  }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Overworld Board"; }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_CLI_HANDLERS_GAME_OVERWORLD_BOARD_COMMANDS_H_
