#ifndef YAZE_CLI_HANDLERS_GAME_OVERWORLD_AREA_SPLIT_COMMANDS_H
#define YAZE_CLI_HANDLERS_GAME_OVERWORLD_AREA_SPLIT_COMMANDS_H

#include <string>

#include "cli/service/resources/command_handler.h"

namespace yaze::cli {

// Splits one complete large area into a north and a south wide area through
// the native model and the native save service. The input ROM is never
// written: the transaction runs on a staged copy, is saved, reopened and
// compared, and is published only with --write to a new --output file.
class OverworldSplitLargeAreaCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-split-large-area"; }
  std::string GetUsage() const override {
    return "overworld-split-large-area --rom <path> --map <hex> "
           "[--output <new-rom> [--write]] [--accept-south-sprite-sets] "
           "[--project <file.yaze>] "
           "[--allow-lyra-layout-writes|--experimental-page-tile16] "
           "[--format <json|text>]";
  }
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override {
    return "Overworld Split Large Area";
  }
  Descriptor Describe() const override {
    Descriptor descriptor;
    descriptor.display_name = GetName();
    descriptor.summary =
        "Split a large area into two wide areas through the native model; "
        "dry-run by default, publishes only to a new --output with --write";
    return descriptor;
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return parser.RequireArgs({"map"});
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
};

}  // namespace yaze::cli

#endif  // YAZE_CLI_HANDLERS_GAME_OVERWORLD_AREA_SPLIT_COMMANDS_H
