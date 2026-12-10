#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_FUN_METRICS_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_FUN_METRICS_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {
namespace handlers {

// Scores dungeon rooms and dungeon-wide rollups for fun & difficulty metrics
// (damage-to-heart ratio, severity, zero-enemy rest beats, breather ratio,
// doorway hazards, sprite-slot limits, tag warnings, and vanilla ALTTP
// reference comparisons). Read-only.
class DungeonFunScoreCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-fun-score"; }
  std::string GetDescription() const {
    return "Score dungeon rooms and rollups for fun and difficulty metrics "
           "(damage-to-heart ratio, rest beats, doorway hazards, sprite slots, "
           "tag sanity, and vanilla ALTTP comparison)";
  }
  std::string GetUsage() const override {
    return "dungeon-fun-score [--room <hex> | --rooms <hex,hex,...> | "
           "--dungeon <id> | --route <hex,hex,...> [--baseline-rom <path>] "
           "[--route-plan <path>] [--entry-profiles <path> --entry-stop <id>]] "
           "[--mail <green|blue|red>] [--hearts <N>] "
           "[--vanilla] [--registry <path>] [--format <json|text>]";
  }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_FUN_METRICS_COMMANDS_H_
