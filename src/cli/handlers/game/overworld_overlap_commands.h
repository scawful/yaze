#ifndef YAZE_CLI_HANDLERS_GAME_OVERWORLD_OVERLAP_COMMANDS_H_
#define YAZE_CLI_HANDLERS_GAME_OVERWORLD_OVERLAP_COMMANDS_H_

#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {
class OverworldOverlapCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-overlap"; }
  std::string GetUsage() const override {
    return "overworld-overlap --map=<hex> --x=<px> --y=<px> "
           "[--form=link|minish] [--anchor-x=<tile> --anchor-y=<tile>] "
           "[--out=<path.png>] [--scale=1..4] "
           "[--graphics-preview=on|off|<manifest.json>]";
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
  std::string GetOutputTitle() const override { return "Overworld overlap"; }
};
}  // namespace yaze::cli::handlers
#endif
