#ifndef YAZE_SRC_CLI_HANDLERS_ROM_PROPOSAL_PREVIEW_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_ROM_PROPOSAL_PREVIEW_COMMANDS_H_

#include <string>

#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

// Writes before/after pictures of a queued private ROM. It reads the queue,
// the project and the ROMs, and creates files only under --out.
class ProposalPreviewCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "proposal-preview"; }
  std::string GetUsage() const override {
    return "proposal-preview --project <file.yaze> --id <id> --out <new_dir> "
           "[--kind <kind>] [--proposals-dir <dir>] [--format <json|text>]";
  }
  bool RequiresRom() const override { return false; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_ROM_PROPOSAL_PREVIEW_COMMANDS_H_
