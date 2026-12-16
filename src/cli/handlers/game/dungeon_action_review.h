#ifndef YAZE_CLI_HANDLERS_GAME_DUNGEON_ACTION_REVIEW_H_
#define YAZE_CLI_HANDLERS_GAME_DUNGEON_ACTION_REVIEW_H_

#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {
class DungeonActionReviewCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-action-review"; }
  std::string GetUsage() const override {
    return "dungeon-action-review --rom=<file> --room=<id> "
           "--graphics-entrance=<id> --approach=x,y --cue=x,y --contact=x,y "
           "--wrong-try=x,y --return=x,y [--recovery=x,y] [--protect=x,y] "
           "[--layer=upper|lower] [--action=<intent>] [--cost=<wrong try "
           "cost>] "
           "[--project-context=<project.yaze>] "
           "[--compiled-build-receipt=<path>] "
           "[--baseline=<rom> "
           "[--baseline-project=<project.yaze>]] [--recording=<path> "
           "--recording-sha256=<declared ROM SHA256>] [--format=json]";
  }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser&) override;
  absl::Status Execute(Rom*, const resources::ArgumentParser&,
                       resources::OutputFormatter&) override;
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  absl::Status ExecuteWithContext(
      Rom*, const resources::ArgumentParser&, resources::OutputFormatter&,
      const resources::CommandInvocationContext&) override;

 private:
  std::string GetOutputTitle() const override { return ""; }
};
}  // namespace yaze::cli::handlers
#endif
