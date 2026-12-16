#ifndef YAZE_CLI_HANDLERS_GAME_GAMEPLAY_REGRESSION_H_
#define YAZE_CLI_HANDLERS_GAME_GAMEPLAY_REGRESSION_H_

#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

class GameplayRegressionCommandHandler final
    : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "playtest-regression"; }
  std::string GetUsage() const override {
    return "playtest-regression --suite=<checks.json|project.yazeproj> "
           "[--report-only] "
           "[--format=json|text]";
  }
  bool RequiresRom() const override { return false; }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Gameplay checks"; }
  Descriptor Describe() const override {
    Descriptor result;
    result.display_name = GetName();
    result.summary =
        "Check a recorded arrival, state-specific OAM, timeline or equal-input "
        "gameplay including the first change in HP. Reads local evidence "
        "without running a ROM.";
    result.entries = {
        {"--suite",
         "Path to the project folder or a yaze.gameplay-checks.v1 suite.", ""},
        {"--report-only",
         "Return a report even when a check fails or is incomplete. Default "
         "exits nonzero.",
         ""},
        {"--format", "json or text.", "json"}};
    return result;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom*, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_CLI_HANDLERS_GAME_GAMEPLAY_REGRESSION_H_
